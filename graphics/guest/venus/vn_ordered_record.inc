/* SPDX-License-Identifier: MIT */

struct vn_ordered_state_packet {
   size_t size;
   bool bcn;
};

static void
vn_ordered_record_state(struct vn_command_buffer *cmd, const void *packet,
                        size_t size, bool track_state)
{
   const struct vn_ordered_state_packet entry = { .size = size, .bcn = track_state };
   if (cmd->ordered_state_size > SIZE_MAX - sizeof(entry) ||
       size > SIZE_MAX - sizeof(entry) - cmd->ordered_state_size)
      goto fail;
   const size_t required = cmd->ordered_state_size + sizeof(entry) + size;
   if (required > cmd->ordered_state_capacity) {
      const size_t capacity = MAX2(required, cmd->ordered_state_capacity <= SIZE_MAX / 2
                                   ? cmd->ordered_state_capacity * 2 : required);
      void *state = vk_realloc(&cmd->base.vk.pool->alloc, cmd->ordered_state, capacity, 8,
                              VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (!state)
         goto fail;
      cmd->ordered_state = state;
      cmd->ordered_state_capacity = capacity;
   }
   char *dst = (char *)cmd->ordered_state + cmd->ordered_state_size;
   memcpy(dst, &entry, sizeof(entry));
   memcpy(dst + sizeof(entry), packet, size);
   cmd->ordered_state_size = required;
   return;

fail:
   vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_OUT_OF_HOST_MEMORY);
}

static VkResult
vn_ordered_record_begin_private(struct vn_command_buffer *cmd, VkCommandBuffer handle,
                                bool preserve_app_state)
{
   const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
   VkResult result = vn_BeginCommandBuffer(handle, &begin);
   if (result != VK_SUCCESS)
      return result;

   struct vn_command_buffer *segment = vn_command_buffer_from_handle(handle);
   struct vn_cs_encoder *cs = &segment->cs;
   /* Venus command requests start with the opcode, flags, and command buffer.
    * The saved packets contain fully encoded arguments, including array data.
    */
   const size_t header = vn_sizeof_VkCommandTypeEXT(NULL) + vn_sizeof_VkFlags(NULL);
   const size_t arguments = header + vn_sizeof_VkCommandBuffer(&handle);
   const char *src = cmd->ordered_state;
   for (size_t offset = 0; offset < cmd->ordered_state_size; ) {
      struct vn_ordered_state_packet entry;
      memcpy(&entry, src + offset, sizeof(entry));
      offset += sizeof(entry);
      assert(entry.size >= arguments);
      if (!vn_cs_encoder_reserve(cs, entry.size))
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      const void *start = cs->cur;
      vn_cs_encoder_write(cs, header, src + offset, header);
      vn_encode_VkCommandBuffer(cs, &handle);
      const size_t tail = entry.size - arguments;
      vn_cs_encoder_write(cs, tail, src + offset + arguments, tail);
      if (preserve_app_state && entry.bcn)
         vn_bcn_save_state(segment, start, entry.size);
      offset += entry.size;
   }
   return vk_command_buffer_get_record_result(&segment->base.vk);
}

static void
vn_ordered_record_release_cut(struct vn_command_buffer *cmd, struct vn_ordered_cut *cut)
{
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
#ifdef VN_TESS_EXECUTION_BUILD
   vn_tess_batch_reset(cmd, &cut->tess);
   vn_DestroyQueryPool(device, cut->ordinary_statistics, alloc);
#endif
   vn_DestroyDescriptorPool(device, cut->instance_pool, alloc);
   if (cut->indirect)
      vn_feedback_buffer_destroy(dev, cut->indirect, alloc);
   vk_free(alloc, cut);
}

static void
vn_ordered_record_reset(struct vn_command_buffer *cmd)
{
   struct vk_command_pool *app_pool = cmd->base.vk.pool;
   const VkAllocationCallbacks *alloc = &app_pool->alloc;
   struct vn_device *dev = vn_device_from_vk(app_pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   if (cmd->ordered_pool)
      vn_DestroyCommandPool(device, cmd->ordered_pool, alloc);

   while (cmd->ordered_cuts) {
      struct vn_ordered_cut *cut = cmd->ordered_cuts;
      cmd->ordered_cuts = cut->next;
      vn_ordered_record_release_cut(cmd, cut);
   }
   cmd->ordered_pool = VK_NULL_HANDLE;
   cmd->ordered_target = VK_NULL_HANDLE;
   cmd->ordered_tail = NULL;
   vk_free(alloc, cmd->ordered_state);
   cmd->ordered_state = NULL;
   cmd->ordered_state_size = 0;
   cmd->ordered_state_capacity = 0;
}

static VkResult
vn_ordered_record_segments(struct vn_command_buffer *cmd, struct vn_ordered_cut *cut,
                           bool batch, bool counted, bool preserve_batch_state, bool instance_capture)
{
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   if (!cmd->ordered_pool) {
      const VkCommandPoolCreateInfo pool = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
         .queueFamilyIndex = cmd->base.vk.pool->queue_family_index,
         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      };
      VkResult result = vn_CreateCommandPool(device, &pool, &cmd->base.vk.pool->alloc,
                                             &cmd->ordered_pool);
      if (result != VK_SUCCESS)
         return result;
   }
   bool native_count = false;
#ifdef VN_TESS_EXECUTION_BUILD
   native_count = counted && cut->tessellation;
#endif
   const VkCommandBufferAllocateInfo alloc = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cmd->ordered_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1 + batch + counted + native_count + instance_capture,
   };
   VkCommandBuffer segments[4];
   VkResult result = vn_AllocateCommandBuffers(device, &alloc, segments);
   if (result != VK_SUCCESS)
      return result;
   cut->continuation = segments[0];
   vn_command_buffer_from_handle(segments[0])->ordered_internal = true;
   result = vn_ordered_record_begin_private(cmd, segments[0], true);
   if (batch && result == VK_SUCCESS) {
      cut->batch = segments[1];
      vn_command_buffer_from_handle(segments[1])->ordered_internal = true;
      result = vn_ordered_record_begin_private(cmd, segments[1], preserve_batch_state);
   }
#ifdef VN_TESS_EXECUTION_BUILD
   if (counted) {
      assert(batch);
      cut->counted_snapshot = segments[2];
      vn_command_buffer_from_handle(segments[2])->ordered_internal = true;
   }
   if (native_count && result == VK_SUCCESS) {
      cut->counted_native = segments[3];
      vn_command_buffer_from_handle(segments[3])->ordered_internal = true;
      result = vn_ordered_record_begin_private(cmd, segments[3], false);
   }
   if (instance_capture && result == VK_SUCCESS) {
      cut->ordinary_capture = segments[3];
      vn_command_buffer_from_handle(segments[3])->ordered_internal = true;
      result = vn_ordered_record_begin_private(cmd, segments[3], false);
   }
#endif
   return result;
}

static bool
vn_ordered_range_query(const struct vn_query_pool *pool)
{
   return pool->ordered_occlusion || pool->ordered_stream;
}

static void
vn_ordered_record_begin_scope(VkCommandBuffer handle, struct vn_ordered_query_scope *scope)
{
   VN_CMD_EMIT_RAW(vkCmdBeginQuery, handle, false, scope->pool, scope->query, scope->flags);
   if (vn_ordered_range_query(vn_query_pool_from_handle(scope->pool)))
      scope->open = true;
   else
      *scope = (struct vn_ordered_query_scope){ 0 };
}

static void
vn_ordered_record_flush_queries(VkCommandBuffer handle)
{
   struct vn_command_buffer *cmd = vn_command_buffer_from_handle(handle);
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      struct vn_ordered_query_scope *scope = &cmd->builder.ordered_queries[i];
      if (scope->pool && !scope->open && !scope->finished)
         vn_ordered_record_begin_scope(handle, scope);
   }
}

static void
vn_ordered_record_stream_draw(VkCommandBuffer handle, VkCommandTypeEXT opcode)
{
   struct vn_command_buffer *cmd = vn_command_buffer_from_handle(handle);
   struct vn_ordered_query_scope *scope = &cmd->builder.ordered_queries[VN_ORDERED_QUERY_STREAM];
   if (!scope->open || !cmd->xfb.native_active)
      return;

   switch (opcode) {
   case VK_COMMAND_TYPE_vkCmdDraw_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawIndexed_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawIndirect_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawIndexedIndirect_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawIndirectCount_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawIndexedIndirectCount_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawIndirectByteCountEXT_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawMultiEXT_EXT:
   case VK_COMMAND_TYPE_vkCmdDrawMultiIndexedEXT_EXT:
   case VK_COMMAND_TYPE_vkCmdExecuteCommands_EXT:
      scope->native_stream_draw = true;
      break;
   default:
      break;
   }
}

static bool
vn_ordered_record_begin_query(VkCommandBuffer handle, VkQueryPool pool,
                              uint32_t query, VkQueryControlFlags flags, uint32_t stream)
{
   struct vn_command_buffer *cmd = vn_command_buffer_from_handle(handle);
   struct vn_command_buffer_builder *builder = &cmd->builder;
   const struct vn_query_pool *query_pool = vn_query_pool_from_handle(pool);
   const bool stream_query = query_pool->ordered_stream && !stream && builder->ordered_batch_enabled &&
      !cmd->xfb.layout && !VN_DEBUG(XFB_ORDER);
   const bool ordered = vn_ordered_range_query(query_pool);
   ++cmd->blend.active_queries;
   if ((!ordered && cmd->blend.active_queries != 1) || !builder->ordered_record ||
       (query_pool->type != VK_QUERY_TYPE_OCCLUSION && !stream_query) ||
       (!cmd->xfb.can_restart_rendering && (builder->in_render_pass || !ordered)))
      return false;

   struct vn_ordered_query_scope *scope =
      &builder->ordered_queries[stream_query ? VN_ORDERED_QUERY_STREAM : VN_ORDERED_QUERY_OCCLUSION];
   if (scope->pool)
      return false;
   *scope = (struct vn_ordered_query_scope) {
      .pool = pool, .query = query, .flags = flags, .inside = builder->in_render_pass,
   };
   if (!scope->inside)
      vn_ordered_record_begin_scope(handle, scope);
   return true;
}

static void
vn_ordered_range_reduce(VkCommandBuffer handle, struct vn_command_buffer *cmd,
                        const struct vn_ordered_query_scope *scope,
                        VkBuffer packed, VkDeviceSize packed_offset, VkBuffer fallback)
{
   const struct vn_query_pool *pool = vn_query_pool_from_handle(scope->pool);
   const struct vn_compute_statistics_batch *batch = scope->batch;
   const struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const struct vn_compute_statistics *stats = dev->compute_statistics;
   const VkDeviceSize offset = scope->query * vn_query_feedback_stride(pool);
   const VkDeviceSize value_bytes = pool->result_array_size * sizeof(uint64_t);
   const struct vn_compute_statistics_push args = {
      .vertices_word = offset / sizeof(uint32_t),
      .primitives_word = pool->ordered_stream || !!(scope->flags & VK_QUERY_CONTROL_PRECISE_BIT),
      .geometry_word = fallback != VK_NULL_HANDLE,
      .count = pool->result_array_size,
      .reduction = VN_STATISTICS_REDUCE_RANGE_QUERY,
   };
   const VkMemoryBarrier accumulate = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
   };
   const VkMemoryBarrier reuse = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
   };
   /* These are physical commands. Leave any deferred logical BeginQuery
    * untouched while the current segment's render instance is closed. */
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   0, 1, &reuse, 0, NULL, 0, NULL);
   if (packed) {
      const VkBufferCopy copy = { .srcOffset = packed_offset, .size = value_bytes };
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, packed, batch->buffer, 1, &copy);
   } else {
      VN_CMD_EMIT_RAW(vkCmdCopyQueryPoolResults, handle, false,
                      scope->pool, scope->query, 1, batch->buffer, 0, value_bytes,
                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
   }
#ifdef VN_TESS_EXECUTION_BUILD
   if (fallback) {
      const VkBufferCopy copy = {
         .srcOffset = offsetof(struct vn_tess_indirect, fallback), .dstOffset = value_bytes,
         .size = 2 * sizeof(uint32_t),
      };
      vn_tess_barrier(handle, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, fallback, batch->buffer, 1, &copy);
   }
#endif
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                   VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &accumulate, 0, NULL, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false,
                   VK_PIPELINE_BIND_POINT_COMPUTE, stats->pipeline);
   VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, handle, false,
                   VK_PIPELINE_BIND_POINT_COMPUTE, stats->layout, 0, 1, &batch->set, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdPushConstants, handle, false, stats->layout,
                   VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args), &args);
   VN_CMD_EMIT_RAW(vkCmdDispatch, handle, false, 1, 1, 1);

   cmd->bcn.dirty = true;
}

static void
vn_ordered_range_reduce_native(VkCommandBuffer handle, struct vn_command_buffer *cmd,
                               const struct vn_ordered_query_scope *scope, bool stream)
{
   if (!stream || scope->native_stream_draw) {
      vn_ordered_range_reduce(handle, cmd, scope, VK_NULL_HANDLE, 0, VK_NULL_HANDLE);
   } else if (scope->stream_fallback) {
      /* A native result may retain old counts even when this physical
       * segment only recorded a zero-work fallback. Use the live GPU-visible
       * draw arguments to accept the result only if that fallback ran.
       */
      vn_ordered_range_reduce(handle, cmd, scope, VK_NULL_HANDLE, 0, scope->stream_fallback);
   }
}

static void
vn_ordered_range_publish(VkCommandBuffer handle, const struct vn_ordered_query_scope *scope)
{
   const struct vn_query_pool *pool = vn_query_pool_from_handle(scope->pool);
   const VkDeviceSize offset = scope->query * vn_query_feedback_stride(pool);
   const VkDeviceSize value_bytes = pool->result_array_size * sizeof(uint64_t);
   const uint64_t available = 1;
   const VkMemoryBarrier publish = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT,
   };
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                   0, 1, &publish, 0, NULL, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdUpdateBuffer, handle, false, pool->fb_buf->buf_handle,
                   offset + value_bytes, sizeof(available), &available);
   vn_cmd_xfb_publish_transfer(handle);
}

static void
vn_ordered_range_flush(VkCommandBuffer handle)
{
   struct vn_command_buffer *cmd = vn_command_buffer_from_handle(handle);
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      struct vn_ordered_query_scope *scope = &cmd->builder.ordered_queries[i];
      if (!scope->finished)
         continue;
      vn_ordered_range_reduce_native(handle, cmd, scope, i == VN_ORDERED_QUERY_STREAM);
      vn_ordered_range_publish(handle, scope);
      *scope = (struct vn_ordered_query_scope){ 0 };
   }
}

static bool
vn_ordered_range_end(VkCommandBuffer handle, struct vn_command_buffer *cmd,
                     const struct vn_query_pool *pool, VkQueryPool handle_pool, uint32_t query, uint32_t stream)
{
   if (stream || !vn_ordered_range_query(pool))
      return false;
   struct vn_command_buffer_builder *builder = &cmd->builder;
   struct vn_ordered_query_scope *scope =
      &builder->ordered_queries[pool->ordered_stream ? VN_ORDERED_QUERY_STREAM : VN_ORDERED_QUERY_OCCLUSION];
   if (scope->pool != handle_pool || scope->query != query || !scope->open)
      return false;
   if (!scope->batch) {
      *scope = (struct vn_ordered_query_scope){ 0 };
      return false;
   }
   scope->open = false;
   scope->finished = true;
   if (!builder->in_render_pass && !builder->xfb_suspending)
      vn_ordered_range_flush(handle);
   return true;
}

static void
vn_ordered_transfer_query_results(VkCommandBuffer handle, const struct vn_query_pool *pool,
                                  uint32_t first, uint32_t count, VkBuffer dst, VkDeviceSize dst_offset,
                                  VkDeviceSize dst_stride, VkQueryResultFlags flags)
{
   const VkDeviceSize src_stride = vn_query_feedback_stride(pool);
   const uint32_t words = pool->result_array_size + !!(flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
   vn_cmd_xfb_before_transfer(handle);
   for (uint32_t i = 0; i < count; ++i) {
      const VkDeviceSize src = (first + i) * src_stride + vn_query_feedback_prefix(pool);
      const VkDeviceSize out = dst_offset + i * dst_stride;
      if (flags & VK_QUERY_RESULT_64_BIT) {
         const VkBufferCopy copy = { src, out, words * sizeof(uint64_t) };
         VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, pool->fb_buf->buf_handle, dst, 1, &copy);
      } else {
         VkBufferCopy copies[ARRAY_SIZE(((struct vn_statistics_result *)0)->counts) + 1];
         assert(words <= ARRAY_SIZE(copies));
         for (uint32_t j = 0; j < words; ++j) {
            copies[j] = (VkBufferCopy) {
               src + j * sizeof(uint64_t), out + j * sizeof(uint32_t), sizeof(uint32_t),
            };
         }
         VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, pool->fb_buf->buf_handle, dst, words, copies);
      }
   }
   vn_cmd_xfb_publish_transfer(handle);
}

static void
vn_ordered_copy_query_results(VkCommandBuffer handle,
                              const struct vn_query_pool *pool, uint32_t first,
                              uint32_t count, VkBuffer dst, VkDeviceSize dst_offset,
                              VkDeviceSize dst_stride, VkQueryResultFlags flags)
{
   if (!count)
      return;
   struct vn_command_buffer *cmd = vn_command_buffer_from_handle(handle);
   const struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const struct vn_buffer *buffer = vn_buffer_from_handle(dst);
   const VkQueueFamilyProperties queue =
      dev->physical_device->queue_family_properties[cmd->base.vk.pool->queue_family_index].queueFamilyProperties;
   const struct vn_compute_statistics *stats = dev->compute_statistics;
   if (!stats || !(queue.queueFlags & VK_QUEUE_COMPUTE_BIT)) {
      vn_ordered_transfer_query_results(handle, pool, first, count, dst, dst_offset, dst_stride, flags);
      return;
   }

   const VkDeviceSize alignment = MAX2(16, dev->physical_device->base.vk.properties.minStorageBufferOffsetAlignment);
   const VkDeviceSize src_stride = vn_query_feedback_stride(pool);
   const VkDeviceSize src_bytes = vn_query_feedback_payload(pool);
   const uint32_t word_bytes = flags & VK_QUERY_RESULT_64_BIT ? sizeof(uint64_t) : sizeof(uint32_t);
   const VkDeviceSize dst_bytes =
      word_bytes * (pool->result_array_size + !!(flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT));
   const VkDeviceSize packed_offset = align64(src_bytes, alignment);
   const VkDeviceSize row_stride = packed_offset + align64(dst_bytes, alignment);
   const bool preserve_results = buffer->tess_transfer_source && !(flags & VK_QUERY_RESULT_PARTIAL_BIT);
   VkBuffer scratch;
   VkResult result = vn_compute_statistics_query_scratch(cmd, count * row_stride, &scratch);
   if (result != VK_SUCCESS) {
      vk_command_buffer_set_error(&cmd->base.vk, result);
      return;
   }

   /* The snapshot and final write both run in TRANSFER, including when
    * the application uses a transfer-only semaphore wait or signal. */
   vn_cmd_xfb_before_transfer(handle);
   for (uint32_t i = 0; i < count; ++i) {
      const VkDeviceSize row = i * row_stride;
      const VkBufferCopy snapshot = {
         (first + i) * src_stride + vn_query_feedback_prefix(pool), row, src_bytes,
      };
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, pool->fb_buf->buf_handle, scratch, 1, &snapshot);
      if (preserve_results) {
         const VkBufferCopy preserve = { dst_offset + i * dst_stride, row + packed_offset, dst_bytes };
         VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, dst, scratch, 1, &preserve);
      } else {
         VN_CMD_EMIT_RAW(vkCmdFillBuffer, handle, false, scratch, row + packed_offset, dst_bytes, 0);
      }
   }

   const VkMemoryBarrier before_pack = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
   };
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                   0, 1, &before_pack, 0, NULL, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE, stats->pipeline);
   const struct vn_compute_statistics_push args = {
      .primitives_word = flags,
      .geometry_word = pool->saturate_on_overflow,
      .count = pool->result_array_size,
      .reduction = VN_STATISTICS_COPY_QUERY,
   };
   for (uint32_t i = 0; i < count; ++i) {
      const VkDeviceSize row = i * row_stride;
      const VkDescriptorBufferInfo input = { scratch, row, src_bytes };
      const VkDescriptorBufferInfo output = { scratch, row + packed_offset, dst_bytes };
      VkDescriptorSet set;
      result = vn_compute_statistics_copy_query(cmd, &input, &output, &set);
      if (result != VK_SUCCESS) {
         vk_command_buffer_set_error(&cmd->base.vk, result);
         return;
      }
      VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, handle, false,
                      VK_PIPELINE_BIND_POINT_COMPUTE, stats->layout, 0, 1, &set, 0, NULL);
      VN_CMD_EMIT_RAW(vkCmdPushConstants, handle, false, stats->layout,
                      VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args), &args);
      VN_CMD_EMIT_RAW(vkCmdDispatch, handle, false, 1, 1, 1);
   }

   vn_cmd_xfb_before_transfer(handle);
   for (uint32_t i = 0; i < count; ++i) {
      const VkBufferCopy copy = { i * row_stride + packed_offset, dst_offset + i * dst_stride, dst_bytes };
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, scratch, dst, 1, &copy);
   }
   vn_cmd_xfb_publish_transfer(handle);
   cmd->bcn.dirty = true;
}

static void
vn_ordered_record_resume(VkCommandBuffer handle,
                         const struct vn_xfb_capture *attachments)
{
   const VkMemoryBarrier reload = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = attachments->attachment_writes,
      .dstAccessMask = attachments->attachment_reads | attachments->attachment_writes,
   };
   if (attachments->attachment_stages)
      VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                      attachments->attachment_stages, attachments->attachment_stages,
                      0, 1, &reload, 0, NULL, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdBeginRendering, handle, false, &attachments->rendering);
}

static void
vn_ordered_range_resume(VkCommandBuffer handle, struct vn_command_buffer *cmd, bool suffix, bool skip_stream)
{
   struct vn_ordered_query_scope *scopes = cmd->builder.ordered_queries;
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      if (skip_stream && i == VN_ORDERED_QUERY_STREAM)
         continue;
      if (scopes[i].batch)
         VN_CMD_EMIT_RAW(vkCmdResetQueryPool, handle, false, scopes[i].pool, scopes[i].query, 1);
   }
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      if (skip_stream && i == VN_ORDERED_QUERY_STREAM)
         continue;
      const struct vn_ordered_query_scope *scope = &scopes[i];
      if (scope->batch && !scope->inside)
         VN_CMD_EMIT_RAW(vkCmdBeginQuery, handle, false, scope->pool, scope->query, scope->flags);
   }
   vn_ordered_record_resume(handle, &cmd->xfb);
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      if (skip_stream && i == VN_ORDERED_QUERY_STREAM)
         continue;
      struct vn_ordered_query_scope *scope = &scopes[i];
      if (!scope->batch)
         continue;
      if (scope->inside)
         VN_CMD_EMIT_RAW(vkCmdBeginQuery, handle, false, scope->pool, scope->query, scope->flags);
      if (suffix) {
         scope->open = true;
         scope->native_stream_draw = false;
         scope->stream_fallback = VK_NULL_HANDLE;
      }
   }
}

static void
vn_ordered_range_stop(VkCommandBuffer handle, struct vn_command_buffer *cmd, bool prefix, bool skip_stream)
{
   const struct vn_ordered_query_scope *scopes = cmd->builder.ordered_queries;
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      if (skip_stream && i == VN_ORDERED_QUERY_STREAM)
         continue;
      const struct vn_ordered_query_scope *scope = &scopes[i];
      if (scope->batch && (!prefix || scope->open) && scope->inside)
         VN_CMD_EMIT_RAW(vkCmdEndQuery, handle, false, scope->pool, scope->query);
   }
   VN_CMD_EMIT_RAW(vkCmdEndRendering, handle, false);
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      if (skip_stream && i == VN_ORDERED_QUERY_STREAM)
         continue;
      const struct vn_ordered_query_scope *scope = &scopes[i];
      if (scope->batch && (!prefix || scope->open) && !scope->inside)
         VN_CMD_EMIT_RAW(vkCmdEndQuery, handle, false, scope->pool, scope->query);
   }
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      if (skip_stream && i == VN_ORDERED_QUERY_STREAM)
         continue;
      const struct vn_ordered_query_scope *scope = &scopes[i];
      if (scope->batch && (!prefix || scope->open))
         vn_ordered_range_reduce_native(handle, cmd, scope, prefix && i == VN_ORDERED_QUERY_STREAM);
   }
}

static bool
vn_ordered_uniform_set(struct vn_device *dev, struct vn_command_buffer *cmd,
                       struct vn_ordered_cut *cut, VkDeviceSize range)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 };
   const VkDescriptorPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 1,
      .pPoolSizes = &size,
   };
   VkResult result = vn_CreateDescriptorPool(device, &pool, alloc, &cut->instance_pool);
   if (result == VK_SUCCESS) {
      const VkDescriptorSetAllocateInfo info = {
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
         .descriptorPool = cut->instance_pool,
         .descriptorSetCount = 1,
         .pSetLayouts = &dev->ordered_instance_set_layout,
      };
      result = vn_AllocateDescriptorSets(device, &info, &cut->instance_set);
   }
   if (result != VK_SUCCESS) {
      vn_DestroyDescriptorPool(device, cut->instance_pool, alloc);
      cut->instance_pool = VK_NULL_HANDLE;
      cut->instance_set = VK_NULL_HANDLE;
      vk_command_buffer_set_error(&cmd->base.vk, result);
      return false;
   }

   const VkDescriptorBufferInfo original = {
      .buffer = cut->indirect->buf_handle,
      .range = range,
   };
   const VkWriteDescriptorSet write = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = cut->instance_set,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
      .pBufferInfo = &original,
   };
   vn_UpdateDescriptorSets(device, 1, &write, 0, NULL);
   return true;
}

static void
vn_ordered_capture_draw_arguments(VkCommandBuffer handle, VkBuffer source, VkDeviceSize offset,
                                  uint32_t count, VkDeviceSize stride, VkDeviceSize size,
                                  VkBuffer destination, VkDeviceSize destination_offset)
{
   const struct vn_indirect_draw_layout layout = {
      .offset = offset, .stride = stride, .command_size = size,
   };
   VkBufferCopy copies[64];
   const uint32_t capacity = stride == size ? count : ARRAY_SIZE(copies);
   for (uint32_t first = 0; first < count;) {
      const struct vn_indirect_copy_batch batch =
         vn_indirect_draw_copy_batch(&layout, count, first, capacity,
                                     destination_offset + first * size, copies);
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, source, destination, batch.region_count, copies);
      first += batch.draw_count;
   }
}

#ifdef VN_TESS_EXECUTION_BUILD
static VkResult
vn_ordered_record_native_count(const struct vn_ordered_cut *cut, struct vn_command_buffer *cmd)
{
   const VkCommandBuffer handle = cut->counted_native;
   const struct vn_indirect_draw_layout *layout = &cut->counted_layout;
   const VkDeviceSize count_offset = offsetof(struct vn_tess_count_indirect, count);
   const VkBuffer count_buffer = cut->indirect->buf_handle;
   const VkMemoryBarrier arguments = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
   };
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                   VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &arguments, 0, NULL, 0, NULL);
   vn_ordered_range_resume(handle, cmd, false, false);
   if (cut->tess.indexed)
      VN_CMD_EMIT_RAW(vkCmdDrawIndexedIndirectCount, handle, false, cut->counted_source, layout->offset,
                      count_buffer, count_offset, cut->counted_max_draws, layout->stride);
   else
      VN_CMD_EMIT_RAW(vkCmdDrawIndirectCount, handle, false, cut->counted_source, layout->offset,
                      count_buffer, count_offset, cut->counted_max_draws, layout->stride);
   vn_ordered_range_stop(handle, cmd, false, false);
   return vn_EndCommandBuffer(handle);
}

static VkResult
vn_ordered_record_ordinary_batch(const struct vn_command_buffer *app, struct vn_ordered_cut *cut,
                                 bool indexed, struct vn_ordered_query_scope *occlusion);
#endif

static bool
vn_ordered_record_draw_impl(VkCommandBuffer handle, VkBuffer source, VkDeviceSize offset,
                            uint32_t draw_count, uint32_t stride, bool indexed, const void *direct,
                            VkBuffer count_source, VkDeviceSize count_offset)
{
   const bool counted = count_source != VK_NULL_HANDLE;
   struct vn_command_buffer *cmd = vn_command_buffer_from_handle(handle);
   struct vn_command_buffer_builder *builder = &cmd->builder;
   const bool batch = builder->ordered_batch_enabled;
   uint32_t pending_queries = 0;
   bool only_ranges = true, query_open = false;
   for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
      const struct vn_ordered_query_scope *scope = &builder->ordered_queries[i];
      if (!scope->pool || scope->finished)
         continue;
      pending_queries++;
      only_ranges &= vn_ordered_range_query(vn_query_pool_from_handle(scope->pool));
      query_open |= scope->open;
   }
   const struct vn_pipeline *pipeline = builder->ordered_pipeline;
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   if (!builder->ordered_record || !cmd->ordered_state_size || !cmd->xfb.can_restart_rendering ||
       !builder->in_render_pass || builder->render_pass ||
       cmd->blend.active_queries != pending_queries || cmd->xfb.active || cmd->xfb.query_mask ||
       cmd->xfb.conditional || builder->xfb_order.active ||
       (batch && (!pipeline || !only_ranges)) ||
       (!batch && (query_open || cmd->xfb.native_active)) || !draw_count ||
       (draw_count > 1 && (!batch || direct))) {
#ifdef VN_TESS_EXECUTION_BUILD
      if (VN_DEBUG(TESS_EXECUTION) && builder->statistics_mask)
         vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION recording-ineligible record=%d batch=%d split=%d "
                "state=%d render=%d reload=%d queries=%u draws=%u",
                builder->ordered_record, batch, builder->ordered_split, !!cmd->ordered_state_size,
                builder->in_render_pass, cmd->xfb.can_restart_rendering, cmd->blend.active_queries, draw_count);
#endif
      return false;
   }

   const struct vn_buffer *source_buf = vn_buffer_from_handle(source);
   const VkDeviceSize draw_size = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
   const VkDeviceSize last = (VkDeviceSize)(draw_count - 1) * stride;
   if (!direct && (!source_buf || !source_buf->indirect_transfer_source)) {
#ifdef VN_TESS_EXECUTION_BUILD
      if (VN_DEBUG(TESS_EXECUTION) && builder->statistics_mask)
         vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION indirect-transfer-unavailable");
#endif
      return false;
   }
   if (!direct && (offset % 4 || (draw_count > 1 && (stride % 4 || stride < draw_size)) ||
                   offset > source_buf->size || last > source_buf->size - offset ||
                   draw_size > source_buf->size - offset - last))
      return false;

   if (counted) {
      const struct vn_buffer *count_buf = vn_buffer_from_handle(count_source);
      if (!batch || cmd->xfb.native_active || dev->device_mask != 1 ||
          (cmd->base.vk.pool->flags & VK_COMMAND_POOL_CREATE_PROTECTED_BIT) ||
          !count_buf->indirect_transfer_source || count_offset % sizeof(uint32_t) || count_offset > count_buf->size ||
          sizeof(uint32_t) > count_buf->size - count_offset)
         return false;
   }
   struct vn_ordered_query_scope *occlusion = &builder->ordered_queries[VN_ORDERED_QUERY_OCCLUSION];
   const bool counted_occlusion = counted && pending_queries == 1 && occlusion->pool && !occlusion->finished;
   if (counted && pending_queries && !counted_occlusion)
      return false;

   bool execute_tessellation = false, execute_ordinary = false, instance_capture = false;
   uint32_t argument_size = (batch ? 2 : 1) * sizeof(VkDrawIndexedIndirectCommand);
#ifdef VN_TESS_EXECUTION_BUILD
   const VkQueueFamilyProperties properties =
      dev->physical_device->queue_family_properties[cmd->base.vk.pool->queue_family_index].queueFamilyProperties;
   const struct vn_tess_execution *execution =
      batch && (properties.queueFlags & VK_QUEUE_COMPUTE_BIT) ? pipeline->tess_execution : NULL;
   const struct vn_vertex_replay_index *index = &cmd->vertex_replay.index;
   const VkQueryPipelineStatisticFlags statistics = builder->statistics_mask;
   const struct vn_query_pool *query = vn_query_pool_from_handle(builder->statistics_pool);
   execute_ordinary = counted && query && (statistics & VN_QUERY_STATISTICS_VS) &&
      !builder->statistics_unavailable && !execution && pipeline->assembly.valid &&
      !pipeline->assembly.has_tessellation &&
      (pipeline->assembly.vertex_without_draw_index || pipeline->ordered_draw_index_pipeline) &&
      !cmd->viewport_pipeline && pipeline->vertex_statistics &&
      vn_cmd_can_capture_statistics_scoped(cmd, counted_occlusion);
   if (execute_ordinary && indexed && VN_DEBUG(ORDERED_COUNT_INSTANCES)) {
      const struct vn_pipeline *variant = vn_pipeline_from_handle(pipeline->vertex_statistics);
      instance_capture = variant->vertex_replay.instance_capture != VK_NULL_HANDLE;
   }
   const bool geometry = execution && execution->geometry;
   const VkQueryPipelineStatisticFlags geometry_capture = geometry ?
      statistics & (VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT |
         (execution->raster_discard ? 0 : VN_QUERY_STATISTICS_CLIPPING_INPUT | VN_QUERY_STATISTICS_CLIPPING_OUTPUT)) : 0;
   const bool capture_positions = geometry_capture && !execution->raster_discard;
   const bool capture_clipping = geometry_capture & VN_QUERY_STATISTICS_CLIPPING_OUTPUT;
   struct vn_ordered_query_scope *geometry_stream = &builder->ordered_queries[VN_ORDERED_QUERY_STREAM];
   const bool app_stream_query = geometry_stream->pool && !geometry_stream->finished;
   const bool capture_stream = execution && execution->stream_primitive_bytes && cmd->xfb.native_active &&
      (app_stream_query || (geometry_capture && execution->raster_discard));
   const bool counted_app_stream = capture_stream && app_stream_query;
   /* Stream-output draws adjoining a split can contribute to occlusion
    * even before the application begins its stream query. */
   const bool ordered_stream_draw = pending_queries && execution &&
      execution->stream_primitive_bytes && cmd->xfb.native_active;
   if (direct && !query && !ordered_stream_draw)
      return false;
   VkDescriptorSet fragment = VK_NULL_HANDLE;
   VkCopyDescriptorSet uniform_copies[VN_TESS_MAX_UNIFORMS];
   const VkDrawIndirectCommand *direct_vertices = indexed ? NULL : direct;
   struct vn_tess_vertex_window vertex_window = { 0 };
   if (direct_vertices) {
      vertex_window.first = direct_vertices->firstVertex;
      vertex_window.count = direct_vertices->vertexCount;
   }
   const bool native_fetch = execution && execution->vertex_capture;
   if (execution && direct) {
      const VkDrawIndexedIndirectCommand *direct_indices = indexed ? direct : NULL;
      const uint32_t count = indexed ? direct_indices->indexCount : direct_vertices->vertexCount;
      const uint32_t instances = indexed ? direct_indices->instanceCount : direct_vertices->instanceCount;
      const uint32_t first = indexed ? direct_indices->firstIndex : 0;
      if (!count || !instances)
         return true;
      if (count % execution->patch_control_points ||
          (!native_fetch && (first >= VN_TESS_INPUT_INDICES || count > VN_TESS_INPUT_INDICES - first)))
         return false;
   }
   VkBufferCopy vertex_copies[VN_TESS_INPUT_VERTICES];
   uint32_t vertex_copy_count = 0, index_count = 0;
   if (native_fetch) {
      execute_tessellation = !cmd->xfb.native_active &&
         vn_tess_can_capture_native(execution, &cmd->xfb.vertex, indexed ? index : NULL);
   } else if (execution) {
      execute_tessellation = vn_tess_can_capture(execution, &cmd->xfb.vertex, indexed ? index : NULL,
                                                &vertex_window, &index_count, vertex_copies, &vertex_copy_count);
   }
   if (execution && !execute_tessellation)
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION unsupported-vertex-or-index-binding");
   if (execute_tessellation && !vn_tess_uniform_bindings(execution, &cmd->vertex_replay, uniform_copies)) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION unsupported-uniform-binding");
      execute_tessellation = false;
   }
   if (cmd->xfb.native_active && (!execute_tessellation || !vn_tess_can_continue_xfb(execution, &cmd->xfb)))
      return false;
   if (query && !execute_ordinary && (!execute_tessellation ||
                 (!geometry && (!execution->statistics || !(statistics & VN_QUERY_STATISTICS_CLIPPING_OUTPUT))) ||
                 (geometry_capture && !capture_positions && !capture_stream &&
                  !dev->physical_device->base.vk.properties.transformFeedbackQueries) ||
                 (geometry_capture && execution->raster_discard && !cmd->xfb.native_active) ||
                 (capture_positions && (!execution->geometry_patch_limit || app_stream_query)) ||
                 (capture_clipping && !execution->geometry_clip_supported))) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION query-ineligible execution=%d mask=0x%x",
             execute_tessellation, statistics);
      return false;
   }
   /* Tessellation execution leaves unrelated draws on their application
    * submit path. The ordinary instance batching probe opts in separately.
    */
   if (!execute_tessellation && !execute_ordinary && (VN_DEBUG(TESS_EXECUTION) || dev->compute_statistics))
      return false;
   if (execute_ordinary)
      argument_size = sizeof(struct vn_tess_count_indirect);
   if (execute_tessellation) {
      argument_size = sizeof(struct vn_tess_indirect);
      if (counted) {
         if (!pipeline->assembly.vertex_without_draw_index)
            return false;
         argument_size = sizeof(struct vn_tess_count_indirect);
      } else if (draw_count > 1) {
         const VkDeviceSize snapshot_size = draw_count * draw_size;
         if (!pipeline->assembly.vertex_without_draw_index || snapshot_size > UINT32_MAX - argument_size)
            return false;
         argument_size += snapshot_size;
      }
      const struct vn_pipeline *raster = vn_pipeline_from_handle(execution->raster);
      if ((statistics & VN_QUERY_STATISTICS_FRAGMENT) && !execution->raster_discard) {
         if (!raster->fragment_statistics) {
            vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION fragment-counter-unavailable");
            return false;
         }
         VkResult result = vn_fragment_statistics_set(dev, (struct vn_query_pool *)query,
                                                      builder->statistics_index, &fragment);
         if (result != VK_SUCCESS) {
            vk_command_buffer_set_error(&cmd->base.vk, result);
            return false;
         }
      }
   }
#else
   if (builder->statistics_pool || cmd->xfb.native_active)
      return false;
#endif
   const bool lowered_draw = execute_tessellation || execute_ordinary;
   if ((!indexed || direct || draw_count > 1) && !lowered_draw)
      return false;
   if (batch && !lowered_draw && !pipeline->ordered_batch_capable)
      return false;
   if (pending_queries && batch && !lowered_draw)
      return false;
   const bool adjust_instance = batch && !lowered_draw && pipeline->ordered_instance_pipeline;
   if (builder->ordered_split && !lowered_draw)
      return false;

   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_ordered_cut *cut =
      vk_zalloc(alloc, sizeof(*cut), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!cut) {
      vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_OUT_OF_HOST_MEMORY);
      return false;
   }
   struct vn_ordered_cut *previous = cmd->ordered_tail;
   if (previous)
      previous->next = cut;
   else
      cmd->ordered_cuts = cut;
   cmd->ordered_tail = cut;

   VkBufferUsageFlags usage = batch
      ? VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : 0;
   if (instance_capture)
      usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
   VkResult result = vn_feedback_buffer_create(dev, argument_size, usage, alloc, &cut->indirect);
   if (result != VK_SUCCESS) {
      vk_command_buffer_set_error(&cmd->base.vk, result);
      return false;
   }
   if (adjust_instance && !vn_ordered_uniform_set(dev, cmd, cut, sizeof(VkDrawIndexedIndirectCommand)))
      return false;

#ifdef VN_TESS_EXECUTION_BUILD
   if (execute_ordinary && !pipeline->assembly.vertex_without_draw_index &&
       !vn_ordered_uniform_set(dev, cmd, cut, offsetof(struct vn_tess_count_indirect, commands)))
      return false;
   if (execute_tessellation) {
      result = vn_tess_batch_create(cmd, &cut->tess, execution, uniform_copies,
                                    geometry_capture && !capture_positions && !app_stream_query && !capture_stream,
                                    capture_positions ? geometry_capture : 0, capture_stream);
      if (result != VK_SUCCESS) {
         vk_command_buffer_set_error(&cmd->base.vk, result);
         return false;
      }
      cut->tess.indexed = indexed;
      cut->tess.vertex_window = vertex_window;
      cut->tess.index_count = index_count;
      cut->tess.patch_control_points = execution->patch_control_points;
      cut->tess.vertex_capture_single_batch = execution->vertex_capture_single_batch;
      cut->tessellation = true;
      cut->statistics = statistics;
      cut->tess.draw_count = draw_count;
   }
   if (counted) {
      cut->counted_source = source;
      cut->counted_layout = (struct vn_indirect_draw_layout){ offset, stride, draw_size };
      cut->counted_max_draws = draw_count;
   }
   if (execute_ordinary)
      cut->statistics = statistics;
#endif

   result = vn_ordered_record_segments(cmd, cut, batch, counted, execute_ordinary, instance_capture);
#ifdef VN_TESS_EXECUTION_BUILD
   if (execute_ordinary && result == VK_SUCCESS) {
      struct vn_ordered_query_scope range = counted_occlusion ? *occlusion : (struct vn_ordered_query_scope){ 0 };
      result = vn_ordered_record_ordinary_batch(cmd, cut, indexed, counted_occlusion ? &range : NULL);
      if (result == VK_SUCCESS && counted_occlusion) {
         occlusion->batch = range.batch;
      } else if (result != VK_SUCCESS) {
         if (previous)
            previous->next = NULL;
         else
            cmd->ordered_cuts = NULL;
         cmd->ordered_tail = previous;
         const VkCommandBuffer unused[] = { cut->batch, cut->continuation, cut->counted_snapshot, cut->ordinary_capture };
         vn_FreeCommandBuffers(vn_device_to_handle(dev), cmd->ordered_pool, 3 + instance_capture, unused);
         vn_ordered_record_release_cut(cmd, cut);
         if (result == VK_ERROR_FEATURE_NOT_PRESENT)
            return false;
      }
   }
#endif
   if (result != VK_SUCCESS) {
      vk_command_buffer_set_error(&cmd->base.vk, result);
      return false;
   }

#ifdef VN_TESS_EXECUTION_BUILD
   if (lowered_draw && query) {
      struct vn_compute_statistics_batch *result_batch;
      VkResult result = vn_compute_statistics_batch(cmd, query, VN_STATISTICS_PACKED, 0, NULL, &result_batch);
      if (result != VK_SUCCESS) {
         vk_command_buffer_set_error(&cmd->base.vk, result);
         return false;
      }
      result_batch->packed_source = cut->indirect->buf_handle;
      result_batch->count = query->result_array_size;
   }
#endif

   if (batch) {
      for (uint32_t i = 0; i < VN_ORDERED_QUERY_COUNT; i++) {
         struct vn_ordered_query_scope *scope = &builder->ordered_queries[i];
         if (!scope->pool || scope->finished || scope->batch)
            continue;
         const struct vn_query_pool *pool = vn_query_pool_from_handle(scope->pool);
         VkResult result = vn_compute_statistics_batch(cmd, pool, VN_STATISTICS_RANGE_QUERY, 0, NULL, &scope->batch);
         if (result != VK_SUCCESS) {
            vk_command_buffer_set_error(&cmd->base.vk, result);
            return false;
         }
      }
   }

   struct vn_command_buffer *suffix = vn_command_buffer_from_handle(cut->continuation);
   struct vn_command_buffer *prefix = cmd->ordered_target
      ? vn_command_buffer_from_handle(cmd->ordered_target) : cmd;

   /* Leave the logical rendering state active. The prefix stores its
    * attachments and captures the draw arguments before signaling
    * the internal fence.
    */
#ifdef VN_TESS_EXECUTION_BUILD
   if (cmd->xfb.native_active)
      vn_tess_xfb_capture(handle, execution, &cut->tess, &cmd->xfb, false);
#endif
   vn_ordered_range_stop(handle, cmd, true, false);
   vn_ordered_range_flush(handle);
#ifdef VN_TESS_EXECUTION_BUILD
   /* The native fallback contributes to the same range as the replay. The
    * prefix has already published any application queries that ended. */
   if (cut->counted_native) {
      result = vn_ordered_record_native_count(cut, cmd);
      if (result != VK_SUCCESS) {
         vk_command_buffer_set_error(&cmd->base.vk, result);
         return false;
      }
   }
#endif
   const VkMemoryBarrier read_args = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   0, 1, &read_args, 0, NULL, 0, NULL);
   if (direct) {
      VN_CMD_EMIT_RAW(vkCmdUpdateBuffer, handle, false, cut->indirect->buf_handle, 0, draw_size, direct);
#ifdef VN_TESS_EXECUTION_BUILD
   } else if (counted) {
      const VkBufferCopy count_copy = vn_indirect_count_copy(count_offset, offsetof(struct vn_tess_count_indirect, count));
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, count_source, cut->indirect->buf_handle, 1, &count_copy);
#endif
   } else {
      VkDeviceSize destination = 0;
#ifdef VN_TESS_EXECUTION_BUILD
      if (draw_count > 1)
         destination = sizeof(struct vn_tess_indirect);
#endif
      vn_ordered_capture_draw_arguments(handle, source, offset, draw_count, stride, draw_size,
                                        cut->indirect->buf_handle, destination);
   }
#ifdef VN_TESS_EXECUTION_BUILD
   if (execute_tessellation && !native_fetch) {
      const struct vn_xfb_vertex_binding *vertex = &cmd->xfb.vertex.bindings[execution->vertex_binding];
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, vertex->buffer,
                      cut->indirect->buf_handle, vertex_copy_count, vertex_copies);
      const VkDeviceSize indices_offset = offsetof(struct vn_tess_indirect, indices);
      if (indexed) {
         const VkBufferCopy index_copy = {
            .srcOffset = index->offset, .dstOffset = indices_offset,
            .size = index_count * sizeof(uint16_t),
         };
         VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, index->buffer,
                         cut->indirect->buf_handle, 1, &index_copy);
      } else {
         uint16_t indices[VN_TESS_INPUT_INDICES];
         for (uint16_t i = 0; i < ARRAY_SIZE(indices); i++)
            indices[i] = i;
         VN_CMD_EMIT_RAW(vkCmdUpdateBuffer, handle, false, cut->indirect->buf_handle,
                         indices_offset, sizeof(indices), indices);
      }
   }
#endif
   const VkMemoryBarrier host_read = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
   };
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                   0, 1, &host_read, 0, NULL, 0, NULL);
   VN_CMD_EMIT_RAW(vkEndCommandBuffer, handle, false);
   vn_cmd_submit(cmd);
   vn_cmd_submit(suffix);
   if (cmd->base.vk.state == MESA_VK_COMMAND_BUFFER_STATE_INVALID ||
       prefix->base.vk.state == MESA_VK_COMMAND_BUFFER_STATE_INVALID ||
       suffix->base.vk.state == MESA_VK_COMMAND_BUFFER_STATE_INVALID) {
      vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_OUT_OF_HOST_MEMORY);
      return false;
   }

   if (batch && !execute_ordinary) {
      const VkCommandBuffer batch_handle = cut->batch;
#ifdef VN_TESS_EXECUTION_BUILD
      if (execute_tessellation) {
         const VkBuffer arguments = cut->indirect->buf_handle;
         const VkQueryPool geometry_query = cut->tess.geometry_query;
         vn_tess_record_generate(batch_handle, execution, &cut->tess, arguments, query && !geometry);
         if (cmd->xfb.native_active)
            vn_tess_xfb_dependency(batch_handle);
         if (geometry_query)
            VN_CMD_EMIT_RAW(vkCmdResetQueryPool, batch_handle, false, geometry_query, 0, 1);
         vn_ordered_range_resume(batch_handle, cmd, false, counted_app_stream);
         if (geometry_query)
            VN_CMD_EMIT_RAW(vkCmdBeginQuery, batch_handle, false, geometry_query, 0, 0);
         vn_tess_record_raster(batch_handle, execution, &cut->tess, fragment, &cmd->xfb);
         if (geometry_query)
            VN_CMD_EMIT_RAW(vkCmdEndQuery, batch_handle, false, geometry_query, 0);
         vn_ordered_range_stop(batch_handle, cmd, false, counted_app_stream);
         if (geometry_capture && !capture_stream) {
            /* When the application already queries stream zero, use that
             * same physical result. Vulkan doesn't allow overlapping queries
             * of the same type and stream. */
            const VkQueryPool pool = geometry_query ? geometry_query : geometry_stream->pool;
            const uint32_t slot = geometry_query ? 0 : geometry_stream->query;
            vn_tess_record_geometry_statistics(batch_handle, &cut->tess, execution,
                                               dev->compute_statistics, arguments, pool, slot);
         }
         vn_tess_record_readback(batch_handle, &cut->tess, arguments);
      } else
#endif
      {
      const VkMemoryBarrier batch_args = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
         .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
      };
      VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, batch_handle, false,
                      VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                      0, 1, &batch_args, 0, NULL, 0, NULL);
      if (adjust_instance) {
         const VkMemoryBarrier original_args = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT,
         };
         struct vn_pipeline_layout *layout = pipeline->ordered_instance_layout;
         VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, batch_handle, false,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         0, 1, &original_args, 0, NULL, 0, NULL);
         VN_CMD_EMIT_RAW(vkCmdBindPipeline, batch_handle, false,
                         VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->ordered_instance_pipeline);
         VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, batch_handle, false,
                         VK_PIPELINE_BIND_POINT_GRAPHICS, vn_pipeline_layout_to_handle(layout),
                         layout->ordered_instance_set, 1, &cut->instance_set, 0, NULL);
         vn_log(dev->instance, "WINETONG_VENUS_QUEUE logical-base-instance");
      }
      vn_ordered_record_resume(batch_handle, &cmd->xfb);
      VN_CMD_EMIT_RAW(vkCmdDrawIndexedIndirect, batch_handle, false,
                      cut->indirect->buf_handle,
                      sizeof(VkDrawIndexedIndirectCommand), 1, 0);
      VN_CMD_EMIT_RAW(vkCmdEndRendering, batch_handle, false);
      }
      const VkResult result = vn_EndCommandBuffer(batch_handle);
      if (result != VK_SUCCESS) {
         vk_command_buffer_set_error(&cmd->base.vk, result);
         return false;
      }
   }

   if (prefix != cmd)
      prefix->base.vk.state = MESA_VK_COMMAND_BUFFER_STATE_EXECUTABLE;

   /* Saved pipeline packets encode their command-buffer handle. Replay the
    * shadowed copies whenever internal compute work changes suffix state.
    */
   SWAP(cmd->bcn.state, suffix->bcn.state);
   SWAP(cmd->bcn.state_size, suffix->bcn.state_size);
   SWAP(cmd->bcn.state_capacity, suffix->bcn.state_capacity);
   cmd->bcn.dirty = false;
   cmd->ordered_target = cut->continuation;
   cmd->builder.ordered_split = true;
   cmd->builder.statistics_fragment_bound = false;
   cmd->viewport_overridden = 0;
#ifdef VN_TESS_EXECUTION_BUILD
   if (execute_tessellation) {
      const VkBuffer arguments = cut->indirect->buf_handle;
      /* A native fallback can read parameters copied by the prefix. */
      vn_tess_barrier(handle, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
      if (cmd->xfb.native_active)
         vn_tess_xfb_dependency(handle);
      if (counted_app_stream) {
         /* Add the split draw once between the native portions of this query. */
         vn_tess_barrier(handle, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_WRITE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
         vn_ordered_range_reduce(handle, cmd, geometry_stream, arguments,
                                 offsetof(struct vn_tess_indirect, stream_result), VK_NULL_HANDLE);
      }
      vn_ordered_range_resume(handle, cmd, true, false);
      if (cmd->xfb.native_active) {
         vn_tess_xfb_capture(handle, execution, &cut->tess, &cmd->xfb, true);
         if (app_stream_query)
            geometry_stream->stream_fallback = arguments;
      }
      if (!counted) {
         const VkDeviceSize fallback = draw_count > 1 ? sizeof(struct vn_tess_indirect) :
            offsetof(struct vn_tess_indirect, fallback);
         if (indexed)
            VN_CMD_EMIT_RAW(vkCmdDrawIndexedIndirect, handle, false, arguments,
                            fallback, draw_count, draw_size);
         else
            VN_CMD_EMIT_RAW(vkCmdDrawIndirect, handle, false, arguments,
                            fallback, draw_count, draw_size);
      }
   } else
#endif
   if (execute_ordinary && counted_occlusion)
      vn_ordered_range_resume(handle, cmd, true, false);
   else
      vn_ordered_record_resume(handle, &cmd->xfb);
   vn_log(dev->instance, "WINETONG_VENUS_QUEUE record-%s-%s", indexed ? "indexed" : "nonindexed",
          execute_ordinary ? "ordinary-count" : counted ? "indirect-count" : direct ? "direct" : "indirect");
   return batch;
}

static bool
vn_ordered_record_draw(VkCommandBuffer handle, VkBuffer source, VkDeviceSize offset,
                       uint32_t draw_count, uint32_t stride, bool indexed, const void *direct)
{
   return vn_ordered_record_draw_impl(handle, source, offset, draw_count, stride, indexed,
                                      direct, VK_NULL_HANDLE, 0);
}

static bool
vn_ordered_record_split(VkCommandBuffer handle, VkBuffer source, VkDeviceSize offset,
                        uint32_t draw_count, uint32_t stride)
{
   return vn_ordered_record_draw(handle, source, offset, draw_count, stride, true, NULL);
}
