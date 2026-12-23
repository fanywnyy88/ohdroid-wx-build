/* SPDX-License-Identifier: MIT */

#include "vn_tessellation_shaders.h"
#include "vn_descriptor_set.h"

enum {
   VN_TESS_STREAM_PRIVATE_START = VN_XFB_STREAM_BUFFER_COUNT * sizeof(uint32_t),
   VN_TESS_STREAM_PRIVATE_END = VN_TESS_STREAM_PRIVATE_START + sizeof(uint32_t),
   VN_TESS_DRAW_END_BYTES = VN_TESS_STATE_DRAW_END * sizeof(uint32_t),
   VN_TESS_FACTOR_OFFSET = VN_TESS_STATE_FACTORS * sizeof(uint32_t),
   VN_TESS_FACTOR_BYTES = VN_TESS_MAX_PATCHES * sizeof(struct vn_tess_domain_patch),
   VN_TESS_DATA_BYTES = (VN_TESS_RASTER_START + VN_TESS_RASTER_SLOTS) * sizeof(float[4]),
   VN_TESS_COUNT_OFFSET = VN_TESS_STATE_COUNTS * sizeof(uint32_t),
   VN_TESS_COUNT_BYTES = VN_TESS_MAX_PATCHES * sizeof(struct vn_tess_domain_counts),
   VN_TESS_POINT_OFFSET = VN_TESS_STATE_POINTS * sizeof(uint32_t),
   VN_TESS_POINT_BYTES = VN_TESS_MAX_PATCHES * VN_TESS_MAX_DOMAIN_POINTS * sizeof(struct vn_tess_domain_point),
   VN_TESS_INDEX_OFFSET = VN_TESS_STATE_INDICES * sizeof(uint32_t),
   VN_TESS_INDEX_BYTES = VN_TESS_MAX_PATCHES * VN_TESS_MAX_DOMAIN_INDICES * sizeof(uint32_t),
   VN_TESS_INPUT_BYTES = offsetof(struct vn_tess_indirect, fallback) -
                         offsetof(struct vn_tess_indirect, batch),
};

static_assert(offsetof(struct vn_tess_geometry_statistics, captured_bytes) == 3 * sizeof(uint32_t),
              "geometry capture follows the clipping result and availability");
static_assert(sizeof(struct vn_tess_batch_statistics) == VN_TESS_STATE_DRAW_START * sizeof(uint32_t),
              "tessellation statistics layout");
static_assert(offsetof(struct vn_tess_batch_statistics, geometry_invocations) ==
              VN_TESS_STATE_GS_INVOCATIONS * sizeof(uint32_t), "tessellation geometry counter layout");
static_assert(offsetof(struct vn_tess_batch_statistics, domain_primitives) ==
              VN_TESS_STATE_DOMAIN_PRIMITIVES * sizeof(uint32_t), "tessellation domain primitive layout");
static_assert(offsetof(struct vn_tess_batch_statistics, clipping_input) == VN_TESS_STATE_CLIP_INPUT * sizeof(uint32_t),
              "tessellation clip counter layout");
static_assert(sizeof(VkDrawIndexedIndirectCommand) == VN_TESS_DRAW_WORDS * sizeof(uint32_t),
              "indexed indirect draw layout");
static_assert(offsetof(struct vn_tess_indirect, indices) - offsetof(struct vn_tess_indirect, batch) ==
              VN_TESS_INPUT_INDEX_WORD * sizeof(uint32_t) &&
              offsetof(struct vn_tess_indirect, vertices) - offsetof(struct vn_tess_indirect, batch) ==
              VN_TESS_INPUT_VERTEX_WORD * sizeof(uint32_t), "tessellation input layout");
static_assert(VN_TESS_INPUT_BYTES == VN_TESS_CAPTURE_WORD * sizeof(uint32_t), "tessellation capture offset");
static_assert(sizeof(struct vn_tess_domain_patch) == VN_TESS_FACTOR_WORDS * sizeof(uint32_t) &&
              sizeof(struct vn_tess_domain_counts) == 2 * sizeof(uint32_t) &&
              sizeof(struct vn_tess_domain_point) == 8, "tessellation domain layout");

static VkDeviceSize
vn_tess_input_size(VkBuffer handle, VkDeviceSize offset)
{
   const struct vn_buffer *buffer = vn_buffer_from_handle(handle);
   return buffer && buffer->tess_transfer_source && !(offset % 4) && offset <= buffer->size ?
      buffer->size - offset : 0;
}

static bool
vn_tess_can_capture(const struct vn_tess_execution *execution, const struct vn_xfb_vertex_state *bindings,
                    const struct vn_vertex_replay_index *index, struct vn_tess_vertex_window *window,
                    uint32_t *index_count, VkBufferCopy copies[VN_TESS_INPUT_VERTICES], uint32_t *copy_count)
{
   const uint32_t slot = execution->vertex_binding;
   const struct vn_xfb_vertex_binding *vertex = &bindings->bindings[slot];
   if (execution->dynamic_stride && !(bindings->stride_mask & BITFIELD_BIT(slot)))
      return false;
   const VkDeviceSize stride = execution->dynamic_stride ? vertex->stride : execution->vertex_stride;
   if (stride > UINT32_MAX || stride % sizeof(float))
      return false;

   const VkDeviceSize width = sizeof(((struct vn_tess_indirect *)0)->vertices[0]);
   const VkDeviceSize vertex_offset = window->first * stride + execution->vertex_offset;
   if (vertex->offset > UINT64_MAX - vertex_offset || (vertex->sized && vertex_offset > vertex->size))
      return false;

   const VkDeviceSize base = vertex->offset + vertex_offset;
   VkDeviceSize vertex_bytes = vn_tess_input_size(vertex->buffer, base);
   if (vertex->sized)
      vertex_bytes = MIN2(vertex_bytes, vertex->size - vertex_offset);
   if (vertex_bytes < width)
      return false;
   /* The bound range only needs to contain the last attribute, including
    * when it ends before the padding at the end of its record. */
   const uint32_t available = stride ? MIN2(1 + (vertex_bytes - width) / stride, VN_TESS_INPUT_VERTICES) :
      VN_TESS_INPUT_VERTICES;
   if (!window->count)
      window->count = available;
   if (window->count > available)
      return false;

   *index_count = window->count;
   if (index) {
      if (!index->bound || index->type != VK_INDEX_TYPE_UINT16)
         return false;
      VkDeviceSize index_bytes = vn_tess_input_size(index->buffer, index->offset);
      if (index->sized)
         index_bytes = MIN2(index_bytes, index->size);
      *index_count = MIN2(index_bytes / sizeof(uint16_t), VN_TESS_INPUT_INDICES);
   }
   if (*index_count < execution->patch_control_points)
      return false;

   /* Stage a packed vec3 array for both the fixture and lowered VS. The
    * application stride and offsets never enter either compute shader. */
   const bool packed = stride == width;
   *copy_count = packed ? 1 : window->count;
   for (uint32_t i = 0; i < *copy_count; i++) {
      copies[i] = (VkBufferCopy) {
         .srcOffset = base + i * stride,
         .dstOffset = offsetof(struct vn_tess_indirect, vertices) + i * width,
         .size = packed ? window->count * width : width,
      };
   }
   return true;
}

static bool
vn_tess_can_capture_native(const struct vn_tess_execution *execution, const struct vn_xfb_vertex_state *state,
                           const struct vn_vertex_replay_index *index)
{
   if (execution->dynamic_stride && (state->stride_mask & execution->vertex_binding_mask) != execution->vertex_binding_mask)
      return false;
   u_foreach_bit(slot, execution->vertex_binding_mask) {
      if (!state->bindings[slot].buffer)
         return false;
   }
   return !index || (index->bound && index->buffer &&
      (index->type == VK_INDEX_TYPE_UINT16 || index->type == VK_INDEX_TYPE_UINT32));
}

static bool
vn_tess_can_continue_xfb(const struct vn_tess_execution *execution, const struct vn_xfb_capture *capture)
{
   if (!execution->xfb_buffers)
      return false;
   u_foreach_bit(slot, execution->xfb_buffers) {
      if (!capture->targets[slot].buffer)
         return false;
   }
   return true;
}

static bool
vn_tess_uniform_bindings(const struct vn_tess_execution *execution, const struct vn_vertex_replay_cmd *state,
                         VkCopyDescriptorSet copies[VN_TESS_MAX_UNIFORMS])
{
   if (execution->uniform_count && state->tess_layout != execution->app_layout)
      return false;
   for (uint32_t i = 0; i < execution->uniform_count; i++) {
      const struct vn_tess_uniform *uniform = &execution->uniforms[i];
      if (uniform->set >= ARRAY_SIZE(state->bindings) || !(state->tess_bound_sets & BITFIELD_BIT(uniform->set)))
         return false;
      const VkDescriptorSet source = state->bindings[uniform->set].set;
      const struct vn_descriptor_set *set = vn_descriptor_set_from_handle(source);
      if (!set || !set->tess_copy_source || !set->layout->tess_copy_source ||
          uniform->binding > set->layout->last_binding)
         return false;
      const struct vn_descriptor_set_layout_binding *binding = &set->layout->bindings[uniform->binding];
      if (binding->type != VN_DESCRIPTOR_TYPE_UNIFORM_BUFFER || binding->count != 1 || binding->tess_update_allowed)
         return false;

      copies[i] = (VkCopyDescriptorSet) {
         .sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,
         .srcSet = source, .srcBinding = uniform->binding,
         .dstBinding = VN_TESS_SCRATCH_BINDINGS + i, .descriptorCount = 1,
      };
   }
   return true;
}

static void
vn_tess_batch_reset(struct vn_command_buffer *cmd, struct vn_tess_batch *batch)
{
   if (!batch->data && !batch->state && !batch->pool && !batch->xfb_cursors && !batch->geometry_query)
      return;
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   vn_DestroyQueryPool(device, batch->geometry_query, alloc);
   vn_DestroyDescriptorPool(device, batch->pool, alloc);
   vn_DestroyBuffer(device, batch->stream_capture, alloc);
   vn_FreeMemory(device, batch->stream_capture_memory, alloc);
   vn_DestroyBuffer(device, batch->geometry_positions, alloc);
   vn_FreeMemory(device, batch->geometry_positions_memory, alloc);
   vn_DestroyBuffer(device, batch->xfb_cursors, alloc);
   vn_FreeMemory(device, batch->xfb_cursor_memory, alloc);
   vn_DestroyBuffer(device, batch->state, alloc);
   vn_FreeMemory(device, batch->state_memory, alloc);
   vn_DestroyBuffer(device, batch->data, alloc);
   vn_FreeMemory(device, batch->data_memory, alloc);
   *batch = (struct vn_tess_batch){ 0 };
}

static VkResult
vn_tess_batch_create(struct vn_command_buffer *cmd, struct vn_tess_batch *batch,
                    const struct vn_tess_execution *execution,
                    VkCopyDescriptorSet *copies, bool geometry_query,
                    VkQueryPipelineStatisticFlags capture_geometry, bool capture_stream)
{
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   const VkDeviceSize alignment = dev->physical_device->base.vk.properties.minStorageBufferOffsetAlignment;
   batch->input_offset = align64(VN_TESS_INDEX_OFFSET + VN_TESS_INDEX_BYTES, alignment);
   batch->vertex_capture_bytes = execution->vertex_capture_bytes;
   const VkDeviceSize input_bytes = VN_TESS_INPUT_BYTES + batch->vertex_capture_bytes;
   VkResult result = vn_buffer_create_device_local(
      dev, alloc, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VN_TESS_DATA_BYTES, &batch->data, &batch->data_memory);
   if (result != VK_SUCCESS)
      goto fail;
   result = vn_buffer_create_device_local(
      dev, alloc, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
      (batch->vertex_capture_bytes ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT : 0),
      batch->input_offset + input_bytes, &batch->state, &batch->state_memory);
   if (result != VK_SUCCESS)
      goto fail;
   if (capture_stream) {
      batch->stream_binding = execution->stream_binding;
      batch->stream_primitive_bytes = execution->stream_primitive_bytes;
      batch->stream_primitives_per_invocation = execution->stream_primitives_per_invocation;
      batch->stream_capture_bytes = execution->stream_capture_bytes;
   }
   if (cmd->xfb.native_active || capture_geometry) {
      VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
      if (capture_stream || capture_geometry)
         usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      if (batch->stream_capture_bytes || capture_geometry)
         usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      const VkDeviceSize bytes = batch->stream_capture_bytes ? VN_TESS_STREAM_PRIVATE_END + sizeof(uint32_t) :
                                 VN_XFB_STREAM_BUFFER_COUNT * sizeof(uint32_t);
      result = vn_buffer_create_device_local(dev, alloc, usage, bytes, &batch->xfb_cursors, &batch->xfb_cursor_memory);
      if (result != VK_SUCCESS)
         goto fail;
   }
   if (batch->stream_capture_bytes) {
      batch->geometry_patch_limit = execution->stream_patch_limit;
      result = vn_buffer_create_device_local(dev, alloc, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT,
         batch->stream_capture_bytes, &batch->stream_capture, &batch->stream_capture_memory);
      if (result != VK_SUCCESS)
         goto fail;
   }
   if (geometry_query) {
      const VkQueryPoolCreateInfo query = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, .queryCount = 1,
      };
      result = vn_CreateQueryPool(device, &query, alloc, &batch->geometry_query);
      if (result != VK_SUCCESS)
         goto fail;
   }
   const bool clip = capture_geometry & VN_QUERY_STATISTICS_CLIPPING_OUTPUT;
   if (capture_geometry) {
      batch->geometry_primitive_bytes = execution->geometry_clip.vertices_per_primitive * sizeof(float[4]);
      batch->geometry_primitives_per_invocation = execution->geometry_primitives_per_invocation;
      batch->geometry_position_bytes =
         (VkDeviceSize)execution->geometry_clip.primitive_capacity * batch->geometry_primitive_bytes;
      batch->geometry_patch_limit = execution->geometry_patch_limit;
      result = vn_buffer_create_device_local(dev, alloc, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
         VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
         2 * sizeof(uint64_t) + batch->geometry_position_bytes, &batch->geometry_positions, &batch->geometry_positions_memory);
      if (result != VK_SUCCESS)
         goto fail;
   }
   const VkDescriptorPoolSize sizes[] = {
      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VN_TESS_SCRATCH_BINDINGS + 4 + 3 * clip },
      { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, execution->uniform_count },
   };
   const VkDescriptorPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 2 + clip, .poolSizeCount = execution->uniform_count ? ARRAY_SIZE(sizes) : 1, .pPoolSizes = sizes,
   };
   result = vn_CreateDescriptorPool(device, &pool, alloc, &batch->pool);
   if (result != VK_SUCCESS)
      goto fail;
   const VkDescriptorSetLayout layouts[] = { execution->set_layout, execution->domain_set_layout,
      clip ? dev->compute_statistics->set_layout : VK_NULL_HANDLE };
   VkDescriptorSet sets[ARRAY_SIZE(layouts)];
   const VkDescriptorSetAllocateInfo descriptors = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = batch->pool, .descriptorSetCount = 2 + clip, .pSetLayouts = layouts,
   };
   result = vn_AllocateDescriptorSets(device, &descriptors, sets);
   if (result != VK_SUCCESS)
      goto fail;
   batch->descriptors = sets[0];
   batch->domain_descriptors = sets[1];
   if (clip)
      batch->geometry_descriptors = sets[2];
   const VkDescriptorBufferInfo buffers[] = {
      { batch->data, 0, VN_TESS_DATA_BYTES },
      { batch->state, 0, VN_TESS_INDEX_OFFSET + VN_TESS_INDEX_BYTES },
      { batch->state, batch->input_offset, input_bytes },
      { batch->state, VN_TESS_FACTOR_OFFSET, VN_TESS_FACTOR_BYTES },
      { batch->state, VN_TESS_COUNT_OFFSET, VN_TESS_COUNT_BYTES },
      { batch->state, VN_TESS_POINT_OFFSET, VN_TESS_POINT_BYTES },
      { batch->state, VN_TESS_INDEX_OFFSET, VN_TESS_INDEX_BYTES },
   };
   VkWriteDescriptorSet writes[ARRAY_SIZE(buffers)];
   for (uint32_t i = 0; i < ARRAY_SIZE(buffers); i++) {
      writes[i] = (VkWriteDescriptorSet) {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = i < VN_TESS_SCRATCH_BINDINGS ? batch->descriptors : batch->domain_descriptors,
         .dstBinding = i < VN_TESS_SCRATCH_BINDINGS ? i : i - VN_TESS_SCRATCH_BINDINGS, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i],
      };
   }
   /* This draw keeps its descriptor set across all batches and resubmissions. */
   for (uint32_t i = 0; i < execution->uniform_count; i++)
      copies[i].dstSet = batch->descriptors;
   vn_UpdateDescriptorSets(device, ARRAY_SIZE(writes), writes, execution->uniform_count, copies);
   if (clip) {
      const VkDescriptorBufferInfo geometry_buffers[] = {
         { batch->geometry_positions, 0, 2 * sizeof(uint64_t) + batch->geometry_position_bytes },
         { batch->state, 0, VN_TESS_DRAW_END_BYTES + 3 * sizeof(uint32_t) },
      };
      for (uint32_t i = 0; i < ARRAY_SIZE(geometry_buffers); i++) {
         writes[i].dstSet = batch->geometry_descriptors;
         writes[i].dstBinding = i;
         writes[i].pBufferInfo = &geometry_buffers[i];
      }
      vn_UpdateDescriptorSets(device, ARRAY_SIZE(geometry_buffers), writes, 0, NULL);
   }
   return VK_SUCCESS;

fail:
   vn_tess_batch_reset(cmd, batch);
   return result;
}

static void
vn_tess_barrier(VkCommandBuffer handle, VkPipelineStageFlags src, VkAccessFlags writes,
               VkPipelineStageFlags dst, VkAccessFlags reads)
{
   const VkMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = writes, .dstAccessMask = reads,
   };
   VN_CMD_EMIT_RAW(vkCmdPipelineBarrier, handle, false, src, dst, 0, 1, &barrier, 0, NULL, 0, NULL);
}

static void
vn_tess_xfb_dependency(VkCommandBuffer handle)
{
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                   VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
                   VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                   VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT |
                   VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT);
}

static void
vn_tess_xfb_capture(VkCommandBuffer handle, const struct vn_tess_execution *execution,
                    const struct vn_tess_batch *batch, const struct vn_xfb_capture *capture, bool begin)
{
   VkBuffer counters[VN_XFB_STREAM_BUFFER_COUNT] = { 0 };
   VkDeviceSize offsets[VN_XFB_STREAM_BUFFER_COUNT] = { 0 };
   u_foreach_bit(slot, execution->xfb_buffers) {
      counters[slot] = batch->xfb_cursors;
      offsets[slot] = slot * sizeof(uint32_t);
      if (begin) {
         const struct vn_xfb_target *target = &capture->targets[slot];
         VN_CMD_EMIT_RAW(vkCmdBindTransformFeedbackBuffersEXT, handle, false,
                         slot, 1, &target->buffer, &target->offset, &target->size);
      }
   }
   const uint32_t count = util_last_bit(execution->xfb_buffers);
   if (begin)
      VN_CMD_EMIT_RAW(vkCmdBeginTransformFeedbackEXT, handle, false, 0, count, counters, offsets);
   else
      VN_CMD_EMIT_RAW(vkCmdEndTransformFeedbackEXT, handle, false, 0, count, counters, offsets);
}

static void
vn_tess_capture_vertex_inputs(VkCommandBuffer handle, const struct vn_tess_execution *execution,
                              const struct vn_tess_batch *batch, VkBuffer arguments)
{
   /* These commands run outside application rendering and queries. The
    * private command buffer already carries the application's IA bindings. */
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                   VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                   VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                   VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                   VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT);
   const VkRenderingInfo rendering = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = { .extent = { 1, 1 } }, .layerCount = 1,
   };
   const VkDeviceSize output = batch->input_offset + VN_TESS_INPUT_BYTES;
   const VkDeviceSize command = offsetof(struct vn_tess_indirect, capture);
   VN_CMD_EMIT_RAW(vkCmdBeginRendering, handle, false, &rendering);
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_GRAPHICS, execution->vertex_capture);
   VN_CMD_EMIT_RAW(vkCmdBindTransformFeedbackBuffersEXT, handle, false,
                   0, 1, &batch->state, &output, &batch->vertex_capture_bytes);
   VN_CMD_EMIT_RAW(vkCmdBeginTransformFeedbackEXT, handle, false, 0, 0, NULL, NULL);
   if (batch->indexed)
      VN_CMD_EMIT_RAW(vkCmdDrawIndexedIndirect, handle, false, arguments, command, 1, 0);
   else
      VN_CMD_EMIT_RAW(vkCmdDrawIndirect, handle, false, arguments, command, 1, 0);
   VN_CMD_EMIT_RAW(vkCmdEndTransformFeedbackEXT, handle, false, 0, 0, NULL, NULL);
   VN_CMD_EMIT_RAW(vkCmdEndRendering, handle, false);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

static void
vn_tess_record_generate(VkCommandBuffer handle, const struct vn_tess_execution *execution,
                        const struct vn_tess_batch *batch, VkBuffer arguments, bool statistics)
{
   if (batch->geometry_positions) {
      /* Start every physical submission from zero, including a reused
       * command buffer on hosts that retain prior capture positions. */
      const uint32_t cursors[] = { 0, UINT32_MAX };
      VN_CMD_EMIT_RAW(vkCmdUpdateBuffer, handle, false, batch->xfb_cursors, 0, sizeof(cursors), cursors);
      vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                      VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT);
   }
   if (batch->stream_primitive_bytes) {
      vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                      VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      const VkBufferCopy before = {
         .srcOffset = batch->stream_binding * sizeof(uint32_t),
         .dstOffset = offsetof(struct vn_tess_indirect, stream_cursors.before),
         .size = sizeof(uint32_t),
      };
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, batch->xfb_cursors, arguments, 1, &before);
      if (batch->stream_capture) {
         const uint32_t cursors[] = { 0, UINT32_MAX };
         VN_CMD_EMIT_RAW(vkCmdUpdateBuffer, handle, false, batch->xfb_cursors,
                         VN_TESS_STREAM_PRIVATE_START, sizeof(cursors), cursors);
         vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                         VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT);
      }
   }
   if (execution->uniform_count)
      vn_tess_barrier(handle, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                      VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_UNIFORM_READ_BIT);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_HOST_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                   VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
   const VkBufferCopy input = {
      .srcOffset = offsetof(struct vn_tess_indirect, batch),
      .dstOffset = batch->input_offset,
      .size = batch->vertex_capture_bytes ? VN_TESS_INPUT_INDEX_WORD * sizeof(uint32_t) : VN_TESS_INPUT_BYTES,
   };
   VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, arguments, batch->state, 1, &input);
   if (batch->vertex_capture_bytes)
      vn_tess_capture_vertex_inputs(handle, execution, batch, arguments);
   VN_CMD_EMIT_RAW(vkCmdFillBuffer, handle, false, batch->state, 0, VN_TESS_DRAW_END_BYTES, 0);
   /* The generation dispatch is fixed-size. Zero factors cull inactive patches. */
   VN_CMD_EMIT_RAW(vkCmdFillBuffer, handle, false, batch->state, VN_TESS_FACTOR_OFFSET, VN_TESS_FACTOR_BYTES, 0);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
   VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE,
                   execution->layout, 0, 1, &batch->descriptors, 0, NULL);
   const uint32_t input_parameter = execution->replay_vertex ? batch->vertex_window.first : execution->input_ftz;
   VN_CMD_EMIT_RAW(vkCmdPushConstants, handle, false, execution->layout, VK_SHADER_STAGE_COMPUTE_BIT,
                   0, sizeof(input_parameter), &input_parameter);
   const VkDeviceSize dispatch_offset = offsetof(struct vn_tess_indirect, dispatch);
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE, execution->input);
   VN_CMD_EMIT_RAW(vkCmdDispatchIndirect, handle, false, arguments, dispatch_offset);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE, execution->control);
   VN_CMD_EMIT_RAW(vkCmdDispatchIndirect, handle, false, arguments, dispatch_offset);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

   const struct vn_tess_domain_dispatch domain = {
      VN_TESS_MAX_PATCHES, VN_TESS_MAX_DOMAIN_POINTS, VN_TESS_MAX_DOMAIN_INDICES,
   };
   VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE,
                   execution->domain_layout, 0, 1, &batch->domain_descriptors, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdPushConstants, handle, false, execution->domain_layout, VK_SHADER_STAGE_COMPUTE_BIT,
                   0, sizeof(domain), &domain);
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE, execution->domain);
   VN_CMD_EMIT_RAW(vkCmdDispatch, handle, false, DIV_ROUND_UP(VN_TESS_MAX_PATCHES, VN_TESS_DOMAIN_WORKGROUP_SIZE), 1, 1);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

   VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE,
                   execution->layout, 0, 1, &batch->descriptors, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE, execution->evaluation);
   VN_CMD_EMIT_RAW(vkCmdDispatchIndirect, handle, false, arguments, dispatch_offset);
   if (statistics) {
      vn_tess_barrier(handle, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
      VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE, execution->statistics);
      VN_CMD_EMIT_RAW(vkCmdPushConstants, handle, false, execution->layout, VK_SHADER_STAGE_COMPUTE_BIT,
                      0, sizeof(execution->clip), &execution->clip);
      VN_CMD_EMIT_RAW(vkCmdDispatchIndirect, handle, false, arguments, offsetof(struct vn_tess_indirect, dispatch));
   }
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                   VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT |
                   VK_ACCESS_TRANSFER_READ_BIT);
}

static void
vn_tess_raster_patches(VkCommandBuffer handle, const struct vn_tess_batch *batch)
{
   for (uint32_t i = 0; i < VN_TESS_MAX_PATCHES; i++)
      VN_CMD_EMIT_RAW(vkCmdDrawIndexedIndirect, handle, false, batch->state,
                      sizeof(struct vn_tess_batch_statistics) + i * sizeof(VkDrawIndexedIndirectCommand), 1, 0);
}

static void
vn_tess_record_raster(VkCommandBuffer handle, const struct vn_tess_execution *execution,
                      const struct vn_tess_batch *batch, VkDescriptorSet fragment,
                      const struct vn_xfb_capture *capture)
{
   const VkDeviceSize offset = VN_TESS_RASTER_START * sizeof(float[4]);
   const struct vn_pipeline *raster = vn_pipeline_from_handle(execution->raster);
   const VkPipeline pipeline = fragment ? raster->fragment_statistics : execution->raster;
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
   if (fragment) {
      struct vn_pipeline_layout *layout = raster->fragment_statistics_layout;
      VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, handle, false, VK_PIPELINE_BIND_POINT_GRAPHICS,
                       vn_pipeline_layout_to_handle(layout), layout->fragment_statistics_set, 1, &fragment, 0, NULL);
   }
   VN_CMD_EMIT_RAW(vkCmdBindVertexBuffers, handle, false, 0, 1, &batch->data, &offset);
   VN_CMD_EMIT_RAW(vkCmdBindIndexBuffer, handle, false, batch->state, VN_TESS_INDEX_OFFSET, VK_INDEX_TYPE_UINT32);
   if (batch->stream_capture) {
      const VkDeviceSize zero = 0, start = VN_TESS_STREAM_PRIVATE_START, end = VN_TESS_STREAM_PRIVATE_END;
      const uint32_t binding = batch->stream_binding;
      VN_CMD_EMIT_RAW(vkCmdBindTransformFeedbackBuffersEXT, handle, false,
                      binding, 1, &batch->stream_capture, &zero, &batch->stream_capture_bytes);
      VN_CMD_EMIT_RAW(vkCmdBeginTransformFeedbackEXT, handle, false, binding, 1, &batch->xfb_cursors, &start);
      vn_tess_raster_patches(handle, batch);
      VN_CMD_EMIT_RAW(vkCmdEndTransformFeedbackEXT, handle, false, binding, 1, &batch->xfb_cursors, &end);
   }
   if (batch->geometry_positions) {
      const VkDeviceSize offset = 2 * sizeof(uint64_t), zero = 0;
      VN_CMD_EMIT_RAW(vkCmdBindTransformFeedbackBuffersEXT, handle, false,
                      0, 1, &batch->geometry_positions, &offset, &batch->geometry_position_bytes);
      VN_CMD_EMIT_RAW(vkCmdBeginTransformFeedbackEXT, handle, false, 0, 1, &batch->xfb_cursors, &zero);
   } else if (capture->native_active) {
      vn_tess_xfb_capture(handle, execution, batch, capture, true);
   }
   vn_tess_raster_patches(handle, batch);
   if (batch->geometry_positions) {
      const VkDeviceSize end_cursor = sizeof(uint32_t);
      VN_CMD_EMIT_RAW(vkCmdEndTransformFeedbackEXT, handle, false, 0, 1, &batch->xfb_cursors, &end_cursor);
   } else if (capture->native_active)
      vn_tess_xfb_capture(handle, execution, batch, capture, false);
}

static void
vn_tess_record_geometry_statistics(VkCommandBuffer handle, const struct vn_tess_batch *batch,
                                   const struct vn_tess_execution *execution, const struct vn_compute_statistics *stats,
                                   VkBuffer arguments, VkQueryPool pool, uint32_t slot)
{
   if (!batch->geometry_positions) {
      const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT;
      VN_CMD_EMIT_RAW(vkCmdCopyQueryPoolResults, handle, false, pool, slot, 1, arguments,
                      offsetof(struct vn_tess_indirect, geometry_stream), 2 * sizeof(uint64_t), flags);
      return;
   }

   /* Copy the end cursor of this physical batch. The start cursor stays
    * zero and is independent of the renderer query pool lifetime.
    */
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                   VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   const VkBufferCopy cursor = {
      .srcOffset = sizeof(uint32_t),
      .dstOffset = offsetof(struct vn_tess_indirect, geometry_statistics.captured_bytes),
      .size = sizeof(uint32_t),
   };
   VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, batch->xfb_cursors, arguments, 1, &cursor);
   if (!batch->geometry_descriptors)
      return;
   const VkBufferCopy header = { .srcOffset = cursor.srcOffset, .size = cursor.size };
   VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, batch->xfb_cursors, batch->geometry_positions, 1, &header);
   const uint32_t initial[] = { 0, 0, 1 };
   const VkDeviceSize offset = VN_TESS_STATE_GS_CLIP_OUTPUT * sizeof(uint32_t);
   VN_CMD_EMIT_RAW(vkCmdUpdateBuffer, handle, false, batch->state, offset, sizeof(initial), initial);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                   VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
   struct vn_clipping_statistics_push clip = execution->geometry_clip;
   clip.flags |= VN_CLIPPING_CAPTURE_BYTE_COUNT;
   VN_CMD_EMIT_RAW(vkCmdBindPipeline, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE, stats->clipping_pipeline);
   VN_CMD_EMIT_RAW(vkCmdBindDescriptorSets, handle, false, VK_PIPELINE_BIND_POINT_COMPUTE,
                   stats->layout, 0, 1, &batch->geometry_descriptors, 0, NULL);
   VN_CMD_EMIT_RAW(vkCmdPushConstants, handle, false, stats->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(clip), &clip);
   VN_CMD_EMIT_RAW(vkCmdDispatch, handle, false, DIV_ROUND_UP(clip.primitive_capacity, VN_CLIPPING_GROUP_SIZE), 1, 1);
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   const VkBufferCopy result = {
      .srcOffset = offset, .dstOffset = offsetof(struct vn_tess_indirect, geometry_statistics), .size = sizeof(initial),
   };
   VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, batch->state, arguments, 1, &result);
}

static void
vn_tess_record_readback(VkCommandBuffer handle, const struct vn_tess_batch *batch, VkBuffer arguments)
{
   const VkBufferCopy result = {
      .dstOffset = offsetof(struct vn_tess_indirect, counters), .size = sizeof(struct vn_tess_batch_statistics),
   };
   VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, batch->state, arguments, 1, &result);
   if (batch->stream_primitive_bytes) {
      vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                      VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      const VkBufferCopy cursors[] = {
         { batch->stream_binding * sizeof(uint32_t), offsetof(struct vn_tess_indirect, stream_cursors.after), sizeof(uint32_t) },
         { VN_TESS_STREAM_PRIVATE_END, offsetof(struct vn_tess_indirect, stream_cursors.private_end), sizeof(uint32_t) },
      };
      VN_CMD_EMIT_RAW(vkCmdCopyBuffer, handle, false, batch->xfb_cursors, arguments, 1 + !!batch->stream_capture, cursors);
   }
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
}

static void
vn_tess_copy_statistics(VkCommandBuffer handle, VkBuffer source, VkBuffer destination, uint32_t count)
{
   vn_tess_barrier(handle, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   const VkBufferCopy copy = {
      .srcOffset = offsetof(struct vn_tess_indirect, statistics), .size = (count + 1) * sizeof(uint64_t),
   };
   VN_CMD_ENQUEUE(vkCmdCopyBuffer, handle, source, destination, 1, &copy);
   vn_cmd_xfb_publish_transfer(handle);
}
