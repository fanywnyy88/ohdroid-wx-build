/* SPDX-License-Identifier: MIT */
#include "vn_ordered_submit_info.h"

/* Keep a logical submission ordered across its physical command segments. */
struct vn_ordered_submit_job {
   struct list_head link;
   VkSubmitInfo2 batch;
   VkFence fence;
   uint32_t prefix_command_count;
   bool legacy;
   const struct vn_ordered_cut *cuts;
};

struct vn_ordered_submit {
   struct vn_queue *queue;
   struct list_head jobs;
   mtx_t mutex;
   cnd_t changed;
   thrd_t thread;
   VkFence prefix_fence;
   bool active;
   bool legacy;
   bool stop;
   VkResult result;
};

static VkResult
vn_ordered_submit_batch(struct vn_ordered_submit *state,
                        const VkSubmitInfo2 *batch,
                        VkFence fence)
{
   struct vn_queue *queue = state->queue;
   if (state->legacy)
      return vn_queue_submit_2_to_1(vn_device_from_vk(queue->base.vk.base.device),
                                    vn_queue_to_handle(queue), batch, fence);
   struct vn_queue_submission submit = {
      .batch_type = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .queue_handle = vn_queue_to_handle(queue),
      .batch_count = 1,
      .submit2_batches = batch,
      .fence_handle = fence,
   };
   return vn_queue_submit(&submit);
}

static VkResult
vn_ordered_wait_segment(const struct vn_ordered_submit *state, VkDevice device)
{
   /* A prefix can wait on a timeline value supplied by a later submission.
    * An implementation deadline would turn a pending dependency into loss.
    */
   VkResult result = vn_WaitForFences(device, 1, &state->prefix_fence, VK_TRUE, UINT64_MAX);
   if (result != VK_SUCCESS)
      return result;
   return vn_ResetFences(device, 1, &state->prefix_fence);
}

#ifdef VN_TESS_EXECUTION_BUILD
struct vn_ordered_tessellation_totals {
   uint64_t control, evaluation, clipping_input, clipping_output;
   uint64_t geometry_invocations, geometry_output, stream_written, stream_needed;
   uint64_t instances, batches;
};

static VkResult
vn_ordered_tessellation_draw(struct vn_ordered_submit *state, struct vn_device *dev,
                             const struct vn_ordered_cut *cut, const VkSubmitInfo2 *submit,
                             VkDrawIndexedIndirectCommand original, uint32_t patch_limit,
                             struct vn_ordered_tessellation_totals *totals)
{
   struct vn_tess_indirect *shared = cut->indirect->data;
   const uint32_t patches_per_instance = original.indexCount / cut->tess.patch_control_points;
   const uint32_t per_batch = patch_limit / patches_per_instance;
   const VkDevice device = vn_device_to_handle(dev);
   totals->instances += original.instanceCount;
   for (uint32_t remaining = original.instanceCount; remaining; ) {
      VkDrawIndexedIndirectCommand batch = original;
      batch.instanceCount = MIN2(remaining, per_batch);
      batch.firstInstance += original.instanceCount - remaining;
      const VkDispatchIndirectCommand dispatch = { batch.instanceCount * patches_per_instance, 1, 1 };
      memcpy(&shared->batch, &batch, sizeof(batch));
      memcpy(&shared->dispatch, &dispatch, sizeof(dispatch));
      if (cut->tess.vertex_capture_bytes) {
         shared->capture = cut->tess.indexed ? (union vn_tess_draw_arguments){ .indexed = batch } :
            (union vn_tess_draw_arguments){ .vertices = {
               .vertexCount = batch.indexCount, .instanceCount = batch.instanceCount,
               .firstVertex = batch.firstIndex, .firstInstance = batch.firstInstance,
            } };
      }

      VkResult result = vn_ordered_submit_batch(state, submit, state->prefix_fence);
      if (result == VK_SUCCESS)
         result = vn_ordered_wait_segment(state, device);
      if (result != VK_SUCCESS)
         return result;

      struct vn_tess_batch_statistics counters;
      memcpy(&counters, &shared->counters, sizeof(counters));
      totals->control += counters.control;
      totals->evaluation += counters.evaluation;
      totals->geometry_invocations += counters.geometry_invocations;
      /* The private capture has space for all output from this batch.
       * Vulkan writes only complete, independently captured primitives.
       */
      if (cut->tess.stream_primitive_bytes) {
         const struct vn_tess_stream_cursors cursor = shared->stream_cursors;
         const uint32_t stride = cut->tess.stream_primitive_bytes;
         const uint32_t written_bytes = cursor.after - cursor.before;
         uint32_t needed = counters.domain_primitives;
         if (cut->tess.stream_capture_bytes) {
            needed = cursor.private_end / stride;
            const uint64_t maximum = (uint64_t)counters.geometry_invocations * cut->tess.stream_primitives_per_invocation;
            if (cursor.private_end > cut->tess.stream_capture_bytes ||
                cursor.private_end % stride || needed > maximum) {
               vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION invalid-private-stream-cursor bytes=%u stride=%u max=%" PRIu64,
                      cursor.private_end, stride, maximum);
               return VK_ERROR_UNKNOWN;
            }
            totals->geometry_output += needed;
         }
         if (cursor.after < cursor.before || written_bytes % stride || written_bytes / stride > needed) {
            vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION invalid-stream-cursor before=%u after=%u stride=%u needed=%u",
                   cursor.before, cursor.after, stride, needed);
            return VK_ERROR_UNKNOWN;
         }
         totals->stream_written += written_bytes / stride;
         totals->stream_needed += needed;
      }
      if (cut->tess.geometry_primitive_bytes) {
         const uint32_t bytes = shared->geometry_statistics.captured_bytes;
         const uint32_t generated = bytes / cut->tess.geometry_primitive_bytes;
         const uint64_t maximum = (uint64_t)counters.geometry_invocations * cut->tess.geometry_primitives_per_invocation;
         if (bytes > cut->tess.geometry_position_bytes || bytes % cut->tess.geometry_primitive_bytes || generated > maximum) {
            vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION invalid-geometry-capture bytes=%u stride=%u max=%" PRIu64,
                   bytes, cut->tess.geometry_primitive_bytes, maximum);
            return VK_ERROR_UNKNOWN;
         }
         totals->geometry_output += generated;
         totals->clipping_input += generated;
      } else if (!cut->tess.stream_capture_bytes && counters.geometry_invocations &&
                 (cut->statistics & VN_QUERY_STATISTICS_GS_OUTPUT)) {
         /* The native stream counter includes primitives that did not fit
          * in the application's transform feedback targets. */
         totals->geometry_output += shared->geometry_stream[1];
      }
      totals->clipping_input += counters.clipping_input;
      totals->clipping_output += counters.clipping_output;
      if (cut->tess.geometry_descriptors) {
         if (!shared->geometry_statistics.valid)
            return VK_ERROR_UNKNOWN;
         totals->clipping_output += shared->geometry_statistics.clipping_output;
      }
      if (counters.unsupported || counters.control != dispatch.x)
         return VK_ERROR_UNKNOWN;
      remaining -= batch.instanceCount;
      totals->batches++;
   }
   return VK_SUCCESS;
}

static bool
vn_ordered_tessellation_arguments(const struct vn_tess_batch *batch, const union vn_tess_draw_arguments *source,
                                  const uint16_t *indices, VkDrawIndexedIndirectCommand *replay)
{
   if (!batch->vertex_capture_bytes)
      return vn_tess_replay_arguments(source, batch->indexed, batch->vertex_window, batch->patch_control_points,
                                       indices, batch->index_count, replay);

   if (batch->indexed) {
      *replay = source->indexed;
   } else {
      /* The indexed layout is private. firstIndex carries the original
       * firstVertex for the point-list capture of a non-indexed draw. */
      *replay = (VkDrawIndexedIndirectCommand) {
         .indexCount = source->vertices.vertexCount, .instanceCount = source->vertices.instanceCount,
         .firstIndex = source->vertices.firstVertex, .firstInstance = source->vertices.firstInstance,
      };
   }
   return replay->indexCount && replay->indexCount % batch->patch_control_points == 0;
}

static VkResult
vn_ordered_snapshot_counted_arguments(struct vn_ordered_submit *state, VkDevice device,
                                      const struct vn_ordered_cut *cut,
                                      const VkCommandBufferSubmitInfo *draw_batch,
                                      uint32_t count, uint32_t first)
{
   const VkCommandBuffer snapshot = cut->counted_snapshot;
   const VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   VkResult result = vn_BeginCommandBuffer(snapshot, &begin);
   if (result != VK_SUCCESS)
      return result;

   VkBufferCopy copies[VN_INDIRECT_COUNT_BATCH_SIZE];
   const struct vn_indirect_copy_batch batch =
      vn_indirect_draw_copy_batch(&cut->counted_layout, count, first, ARRAY_SIZE(copies),
                                  offsetof(struct vn_tess_count_indirect, commands), copies);
   assert(batch.draw_count);
   const VkMemoryBarrier read_arguments = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   vn_CmdPipelineBarrier(snapshot, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &read_arguments, 0, NULL, 0, NULL);
   vn_CmdCopyBuffer(snapshot, cut->counted_source, cut->indirect->buf_handle,
                    batch.region_count, copies);
   const VkMemoryBarrier host_read = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
   };
   vn_CmdPipelineBarrier(snapshot, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &host_read, 0, NULL, 0, NULL);
   result = vn_EndCommandBuffer(snapshot);
   if (result != VK_SUCCESS)
      return result;

   VkCommandBufferSubmitInfo copy = *draw_batch;
   copy.commandBuffer = snapshot;
   const VkSubmitInfo2 submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = &copy,
   };
   result = vn_ordered_submit_batch(state, &submit, state->prefix_fence);
   if (result != VK_SUCCESS)
      return result;
   return vn_ordered_wait_segment(state, device);
}

static void
vn_ordered_count_instance_args(struct vn_tess_count_indirect *feedback, const union vn_tess_draw_arguments *draw,
                               bool indexed, uint32_t instances, uint32_t first)
{
   feedback->draw.original = *draw;
   if (indexed) {
      feedback->draw.original.indexed.instanceCount = instances;
      feedback->draw.original.indexed.firstInstance = first;
   } else {
      feedback->draw.original.vertices.instanceCount = instances;
      feedback->draw.original.vertices.firstInstance = first;
   }
}

static VkResult
vn_ordered_count_input_capture(struct vn_ordered_submit *state, struct vn_device *dev,
                               const struct vn_ordered_cut *cut, const VkSubmitInfo2 *submit,
                               const struct vn_tess_count_indirect *feedback,
                               uint32_t vertices, uint32_t instances, bool *complete)
{
   assert(submit->commandBufferInfoCount == 1);
   VkCommandBufferSubmitInfo command = *submit->pCommandBufferInfos;
   command.commandBuffer = cut->ordinary_capture;
   VkSubmitInfo2 capture = *submit;
   capture.pCommandBufferInfos = &command;
   VkResult result = vn_ordered_submit_batch(state, &capture, state->prefix_fence);
   if (result != VK_SUCCESS)
      return result;
   result = vn_ordered_wait_segment(state, vn_device_to_handle(dev));
   if (result != VK_SUCCESS)
      return result;

   const struct vn_vertex_instance_capture_feedback inputs = feedback->instance_capture;
   const uint32_t stride = cut->ordinary_capture_stride;
   const bool indices_ready = !cut->ordinary_capture_restart || inputs.indices_written == (uint64_t)vertices * sizeof(uint32_t);
   const bool empty_restart = cut->ordinary_capture_restart && !inputs.vertices[0] && !inputs.vertices[1];
   const bool valid_counts = empty_restart || (inputs.vertices[0] == vertices && inputs.vertices[1] == instances);
   const bool valid_writes = inputs.written[0] == (uint64_t)inputs.vertices[0] * stride &&
      inputs.written[1] == (uint64_t)inputs.vertices[1] * stride;
   *complete = feedback->force_native ? !inputs.vertices[0] && !inputs.vertices[1] && valid_writes :
                                      indices_ready && valid_counts && valid_writes;
   if (!*complete)
      vn_log(dev->instance, "WINETONG_VENUS_QUEUE incomplete-instance-capture slot=%u inputs=%u,%u bytes=%u,%u indices=%u",
             feedback->draw_index, inputs.vertices[0], inputs.vertices[1], inputs.written[0], inputs.written[1],
             inputs.indices_written);
   return VK_SUCCESS;
}

static VkResult
vn_ordered_count_draw_instances(struct vn_ordered_submit *state, struct vn_device *dev,
                                const struct vn_ordered_cut *cut, const VkSubmitInfo2 *submit,
                                const union vn_tess_draw_arguments *draw, bool indexed,
                                uint32_t draw_index, uint32_t fields, uint64_t *totals, bool *complete)
{
   const VkDevice device = vn_device_to_handle(dev);
   struct vn_tess_count_indirect *feedback = cut->indirect->data;
   const uint32_t vertices = indexed ? draw->indexed.indexCount : draw->vertices.vertexCount;
   const uint32_t instances = indexed ? draw->indexed.instanceCount : draw->vertices.instanceCount;
   const uint32_t first = indexed ? draw->indexed.firstInstance : draw->vertices.firstInstance;
   const struct vn_vertex_replay_limits *limits = &cut->ordinary_instance_limits;
   const uint32_t primitives = limits->clip_amplification ?
      vn_assembled_primitive_count(limits->topology, vertices, 0) : 0;
   const uint32_t capacity = vn_vertex_replay_batch_limit(limits, vertices, instances, first, primitives);
   uint32_t step = capacity ? capacity : instances;
   feedback->draw_index = draw_index;
   feedback->base_instance = first;
   /* A single instance can still exceed the capture budget. Keep that draw
    * native and let the replay statistics remain unavailable. */
   feedback->force_native = (limits->clip_amplification &&
      primitives > limits->clip_capacity / limits->clip_amplification) || (cut->ordinary_capture && !capacity);

   bool capture_ready = false;
   if (cut->ordinary_capture && !feedback->force_native) {
      /* Check every physical part before running a shader with application
       * side effects. If any read is incomplete, execute the original draw
       * once with its original arguments. The fixed scratch is then reused.
       */
      for (uint32_t remaining = instances; remaining;) {
         const uint32_t size = MIN2(remaining, step);
         vn_ordered_count_instance_args(feedback, draw, indexed, size, first + (instances - remaining));
         bool valid;
         VkResult result = vn_ordered_count_input_capture(state, dev, cut, submit, feedback, vertices, size, &valid);
         if (result != VK_SUCCESS)
            return result;
         if (!valid) {
            feedback->force_native = true;
            step = instances;
            break;
         }
         remaining -= size;
      }
      capture_ready = !feedback->force_native && step >= instances;
   }

   for (uint32_t remaining = instances; remaining;) {
      const uint32_t size = MIN2(remaining, step);
      const uint32_t base = first + (instances - remaining);
      vn_ordered_count_instance_args(feedback, draw, indexed, size, base);
      if (cut->ordinary_capture && !capture_ready) {
         bool valid;
         VkResult result = vn_ordered_count_input_capture(state, dev, cut, submit, feedback, vertices, size, &valid);
         if (result != VK_SUCCESS)
            return result;
         /* An inconsistent second capture cannot be retried after any
          * application shader may already have executed. */
         if (!valid)
            return VK_ERROR_UNKNOWN;
      }
      VkResult result = vn_ordered_submit_batch(state, submit, state->prefix_fence);
      if (result != VK_SUCCESS)
         return result;
      result = vn_ordered_wait_segment(state, device);
      if (result != VK_SUCCESS)
         return result;
      remaining -= size;

      if (!*complete)
         continue;
      uint64_t values[VN_TESS_STATISTICS_COUNT];
      result = vn_GetQueryPoolResults(device, cut->ordinary_statistics, 0, 1,
                                      fields * sizeof(*values), values, fields * sizeof(*values),
                                      VK_QUERY_RESULT_64_BIT);
      if (result == VK_NOT_READY) {
         /* Native oversized vertices or an incomplete capture cannot supply
          * missing counters. Preserve the draws and their side effects.
          */
         *complete = false;
      } else if (result != VK_SUCCESS) {
         return result;
      } else {
         for (uint32_t field = 0; field < fields; field++)
            totals[field] += values[field];
      }
   }
   if (step < instances)
      vn_log(dev->instance, "WINETONG_VENUS_QUEUE ordinary-instance-batches indexed=%d slot=%u instances=%u "
             "first_instance=%u batches=%u max_batch=%u",
             indexed, draw_index, instances, first, instances / step + (instances % step != 0), step);
   return VK_SUCCESS;
}

static VkResult
vn_ordered_ordinary_counted_draws(struct vn_ordered_submit *state, struct vn_device *dev,
                                  const struct vn_ordered_cut *cut,
                                  const VkCommandBufferSubmitInfo *draw_batch)
{
   const VkDevice device = vn_device_to_handle(dev);
   struct vn_tess_count_indirect *feedback = cut->indirect->data;
   const size_t stride = cut->counted_layout.command_size;
   const bool indexed = stride == sizeof(VkDrawIndexedIndirectCommand);
   const uint32_t count = vn_indirect_count_read(&feedback->count, cut->counted_max_draws);
   const uint32_t fields = util_bitcount(cut->statistics);
   uint64_t totals[VN_TESS_STATISTICS_COUNT + 1] = { 0 };
   bool complete = true;
   uint32_t executed = 0;
   const VkSubmitInfo2 submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = draw_batch,
   };

   for (uint32_t first = 0; first < count;) {
      VkResult result = vn_ordered_snapshot_counted_arguments(state, device, cut, draw_batch, count, first);
      if (result != VK_SUCCESS)
         return result;
      const uint32_t length = MIN2(count - first, VN_INDIRECT_COUNT_BATCH_SIZE);
      for (uint32_t i = 0; i < length; i++) {
         union vn_tess_draw_arguments draw = { 0 };
         memcpy(&draw, feedback->commands + i * stride, stride);
         if (!vn_tess_draw_has_work(&draw, indexed))
            continue;

         result = vn_ordered_count_draw_instances(state, dev, cut, &submit, &draw,
                                                   indexed, first + i, fields, totals, &complete);
         if (result != VK_SUCCESS)
            return result;
         executed++;
      }
      first += length;
   }

   totals[fields] = complete;
   memcpy(feedback->draw.statistics, totals, (fields + 1) * sizeof(*totals));
   vn_log(dev->instance, "WINETONG_VENUS_QUEUE ordinary-count indexed=%d count=%u max=%u executed=%u available=%d",
          indexed, count, cut->counted_max_draws, executed, complete);
   return VK_SUCCESS;
}

static VkResult
vn_ordered_tessellation_batches(struct vn_ordered_submit *state, struct vn_device *dev,
                                 const struct vn_ordered_cut *cut,
                                 const VkCommandBufferSubmitInfo *draw_batch)
{
   struct vn_tess_indirect *shared = cut->indirect->data;
   struct vn_tess_count_indirect *counted = cut->counted_snapshot ? cut->indirect->data : NULL;
   const bool indexed = cut->tess.indexed;
   const bool multiple = cut->tess.draw_count > 1;
   const size_t stride = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
   const uint32_t draw_count = counted ? vn_indirect_count_read(&counted->count, cut->counted_max_draws)
                                       : cut->tess.draw_count;
   char *commands = multiple ? (char *)(shared + 1) : (char *)&shared->original;
   if (counted)
      commands = (char *)counted->commands;
   const uint32_t capacity = counted ? VN_INDIRECT_COUNT_BATCH_SIZE : draw_count;
   const uint32_t patch_limit = cut->tess.geometry_patch_limit ? cut->tess.geometry_patch_limit : VN_TESS_MAX_PATCHES;
   const VkDevice device = vn_device_to_handle(dev);
   uint16_t indices[VN_TESS_INPUT_INDICES];
   memcpy(indices, shared->indices, cut->tess.index_count * sizeof(*indices));
   if (cut->statistics)
      memset(shared->statistics, 0, sizeof(shared->statistics));
   if (cut->tess.stream_primitive_bytes)
      memset(shared->stream_result, 0, sizeof(shared->stream_result));
   shared->fallback = (union vn_tess_draw_arguments){ 0 };

   const VkSubmitInfo2 submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = draw_batch,
   };
   struct vn_ordered_tessellation_totals totals = { 0 };
   /* Preflight every actual argument before emitting translated draws. A
    * counted command submits its native recording only on fallback.
    * Untranslated statistics keep their availability zero.
    */
   for (uint32_t pass = 0; pass < 2; ++pass) {
      for (uint32_t first = 0; first < draw_count;) {
         const uint32_t length = MIN2(draw_count - first, capacity);
         if (counted) {
            const VkResult result = vn_ordered_snapshot_counted_arguments(state, device, cut, draw_batch,
                                                                          draw_count, first);
            if (result != VK_SUCCESS)
               return result;
         }
         for (uint32_t i = 0; i < length; ++i) {
            union vn_tess_draw_arguments original = { 0 };
            memcpy(&original, commands + i * stride, stride);
            if (!vn_tess_draw_has_work(&original, indexed))
               continue;
            VkDrawIndexedIndirectCommand replay;
            if (!vn_ordered_tessellation_arguments(&cut->tess, &original, indices, &replay) ||
                !vn_tess_replay_fits_batch(&replay, cut->tess.patch_control_points, patch_limit,
                                          cut->tess.vertex_capture_single_batch)) {
               if (pass)
                  return VK_ERROR_UNKNOWN;
               vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION native-fallback");
               if (counted) {
                  VkCommandBufferSubmitInfo native = *draw_batch;
                  native.commandBuffer = cut->counted_native;
                  VkSubmitInfo2 fallback = submit;
                  fallback.pCommandBufferInfos = &native;
                  VkResult result = vn_ordered_submit_batch(state, &fallback, state->prefix_fence);
                  return result == VK_SUCCESS ? vn_ordered_wait_segment(state, device) : result;
               }
               /* Identify non-empty native work to the fixed-draw range reducer. */
               shared->fallback = multiple ? (union vn_tess_draw_arguments){ .indexed = { 1, 1 } } : original;
               return VK_SUCCESS;
            }
            if (pass) {
               const VkResult result =
                  vn_ordered_tessellation_draw(state, dev, cut, &submit, replay, patch_limit, &totals);
               if (result != VK_SUCCESS)
                  return result;
            }
         }
         first += length;
      }
   }
   if (counted) {
      vn_log(dev->instance, "WINETONG_VENUS_QUEUE runtime-count indexed=%d count=%u max=%u captured_batches=%u",
             indexed, draw_count, cut->counted_max_draws,
             draw_count / capacity + (draw_count % capacity != 0));
   } else if (multiple) {
      /* A translated batch leaves only empty commands for the static native
       * fallback in the suffix. A new prefix captures them on every submit. */
      memset(commands, 0, draw_count * stride);
   }
   if (cut->tess.stream_primitive_bytes) {
      shared->stream_result[0] = totals.stream_written;
      shared->stream_result[1] = totals.stream_needed;
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION app-stream written=%" PRIu64 " needed=%" PRIu64,
             totals.stream_written, totals.stream_needed);
   }
   if (cut->statistics) {
      /* The input kernel runs the vertex stage for every submitted reference. */
      const uint64_t vertices = totals.control * cut->tess.patch_control_points;
      const uint64_t values[VN_TESS_STATISTICS_COUNT] = {
         vertices, totals.control, vertices, totals.geometry_invocations, totals.geometry_output,
         totals.clipping_input, totals.clipping_output, 0, totals.control, totals.evaluation, 0,
      };
      uint32_t next = 0;
      u_foreach_bit(bit, cut->statistics) {
         assert(bit < ARRAY_SIZE(values));
         shared->statistics[next++] = values[bit];
      }
      shared->statistics[next] = 1;
   }
   if (totals.batches) {
      vn_log(dev->instance,
             "WINETONG_VENUS_TESSELLATION instances=%" PRIu64 " batches=%" PRIu64 " control=%" PRIu64
             " evaluation=%" PRIu64 " clip_input=%" PRIu64 " clip_output=%" PRIu64,
             totals.instances, totals.batches, totals.control, totals.evaluation, totals.clipping_input, totals.clipping_output);
   }
   return VK_SUCCESS;
}
#endif

static VkResult
vn_ordered_draw_batches(struct vn_ordered_submit *state,
                         struct vn_device *dev,
                         const struct vn_ordered_cut *cut,
                         const VkCommandBufferSubmitInfo *draw_batch,
                         const VkDrawIndexedIndirectCommand *args)
{
   /* This diagnostic replays instance-indexed draws with an explicit limit.
    * Each submission can reuse the incoming bindings and the same argument
    * slot after the preceding internal fence. The application has no query
    * active at the cut. Translated shader execution has a separate budget.
    */
   const uint32_t instance_count = args->indexCount ? args->instanceCount : 0;
   const uint32_t batch_limit =
      instance_count && args->firstInstance > UINT32_MAX - (instance_count - 1)
      ? instance_count : 5;
   const VkDevice device = vn_device_to_handle(dev);
   const VkSubmitInfo2 submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = draw_batch,
   };

   uint32_t batches = 0;
   for (uint32_t first = 0; first < instance_count; ) {
      VkDrawIndexedIndirectCommand batch_args = *args;
      batch_args.instanceCount = MIN2(instance_count - first, batch_limit);
      batch_args.firstInstance += first;
      memcpy((char *)cut->indirect->data + sizeof(*args), &batch_args, sizeof(batch_args));

      VkResult result = vn_ordered_submit_batch(state, &submit, state->prefix_fence);
      if (result != VK_SUCCESS)
         return result;
      result = vn_ordered_wait_segment(state, device);
      if (result != VK_SUCCESS)
         return result;

      first += batch_args.instanceCount;
      batches++;
   }

   vn_log(dev->instance, "WINETONG_VENUS_QUEUE runtime-batches instances=%u "
          "first_instance=%u batches=%u", args->instanceCount, args->firstInstance, batches);
   return VK_SUCCESS;
}

static VkResult
vn_ordered_submit_job_run(struct vn_ordered_submit *state,
                          const struct vn_ordered_submit_job *job)
{
   VkSubmitInfo2 suffix = job->batch;
   if (job->prefix_command_count) {
      struct vn_queue *queue = state->queue;
      struct vn_device *dev = vn_device_from_vk(queue->base.vk.base.device);
      VkDevice device = vn_device_to_handle(dev);
      const VkSubmitInfo2 prefix = vn_ordered_submit_prefix(&job->batch, job->prefix_command_count);
      VkResult result = vn_ordered_submit_batch(state, &prefix,
                                                state->prefix_fence);
      if (result != VK_SUCCESS)
         return result;

      vn_log(dev->instance, "WINETONG_VENUS_QUEUE split-prefix");
      result = vn_ordered_wait_segment(state, device);
      if (result != VK_SUCCESS)
         return result;

      const VkCommandBufferSubmitInfo *app = &job->batch.pCommandBufferInfos[job->prefix_command_count - 1];
      for (const struct vn_ordered_cut *cut = job->cuts; cut; cut = cut->next) {
         VkCommandBufferSubmitInfo draw = *app;
         draw.commandBuffer = cut->batch;
#ifdef VN_TESS_EXECUTION_BUILD
         if (cut->ordinary_statistics)
            result = vn_ordered_ordinary_counted_draws(state, dev, cut, &draw);
         else if (cut->tessellation)
            result = vn_ordered_tessellation_batches(state, dev, cut, &draw);
         else
#endif
         {
            VkDrawIndexedIndirectCommand args;
            memcpy(&args, cut->indirect->data, sizeof(args));
            vn_log(dev->instance, "WINETONG_VENUS_QUEUE indexed-indirect-args indices=%u "
                   "instances=%u first_index=%u vertex_offset=%d first_instance=%u",
                   args.indexCount, args.instanceCount, args.firstIndex, args.vertexOffset,
                   args.firstInstance);
            if (draw.commandBuffer)
               result = vn_ordered_draw_batches(state, dev, cut, &draw, &args);
         }
         if (result != VK_SUCCESS)
            return result;

         if (cut->next) {
            VkCommandBufferSubmitInfo continuation = *app;
            continuation.commandBuffer = cut->continuation;
            const VkSubmitInfo2 between = {
               .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
               .commandBufferInfoCount = 1,
               .pCommandBufferInfos = &continuation,
            };
            result = vn_ordered_submit_batch(state, &between, state->prefix_fence);
            if (result == VK_SUCCESS)
               result = vn_ordered_wait_segment(state, device);
            if (result != VK_SUCCESS)
               return result;
         }
      }

      suffix = vn_ordered_submit_suffix(&job->batch, job->prefix_command_count);
      vn_log(dev->instance, "WINETONG_VENUS_QUEUE split-suffix");
   }
   return vn_ordered_submit_batch(state, &suffix, job->fence);
}

static int
vn_ordered_submit_worker(void *data)
{
   struct vn_ordered_submit *state = data;
   struct vk_device *device = state->queue->base.vk.base.device;
   const VkAllocationCallbacks *alloc = &device->alloc;

   mtx_lock(&state->mutex);
   for (;;) {
      while (list_is_empty(&state->jobs) && !state->stop)
         cnd_wait(&state->changed, &state->mutex);

      if (list_is_empty(&state->jobs))
         break;

      struct vn_ordered_submit_job *job =
         list_first_entry(&state->jobs, struct vn_ordered_submit_job, link);
      list_del(&job->link);
      state->active = true;
      VkResult result = state->result;
      mtx_unlock(&state->mutex);

      if (result == VK_SUCCESS) {
         state->legacy = job->legacy;
         result = vn_ordered_submit_job_run(state, job);
         if (result != VK_SUCCESS)
            result = vk_device_set_lost(device, "ordered submit diagnostic: %d",
                                        result);
      }
      vk_free(alloc, job);

      mtx_lock(&state->mutex);
      state->active = false;
      state->result = result;
      cnd_broadcast(&state->changed);
   }
   mtx_unlock(&state->mutex);
   return 0;
}

VkResult
vn_ordered_submit_drain(struct vn_queue *queue)
{
   struct vn_ordered_submit *state = queue->ordered_submit;
   if (!state)
      return VK_SUCCESS;

   mtx_lock(&state->mutex);
   while (state->active || !list_is_empty(&state->jobs))
      cnd_wait(&state->changed, &state->mutex);
   VkResult result = state->result;
   mtx_unlock(&state->mutex);
   return result;
}

void
vn_ordered_submit_fini(struct vn_queue *queue)
{
   struct vn_ordered_submit *state = queue->ordered_submit;
   if (!state)
      return;

   mtx_lock(&state->mutex);
   state->stop = true;
   cnd_signal(&state->changed);
   mtx_unlock(&state->mutex);
   thrd_join(state->thread, NULL);
   cnd_destroy(&state->changed);
   mtx_destroy(&state->mutex);
   struct vk_device *device = queue->base.vk.base.device;
   vn_DestroyFence(vk_device_to_handle(device), state->prefix_fence, NULL);
   vk_free(&device->alloc, state);
   queue->ordered_submit = NULL;
}

static VkResult
vn_ordered_submit_init(struct vn_queue *queue)
{
   struct vk_device *device = queue->base.vk.base.device;
   const VkAllocationCallbacks *alloc = &device->alloc;
   struct vn_ordered_submit *state =
      vk_zalloc(alloc, sizeof(*state), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!state)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   state->queue = queue;
   list_inithead(&state->jobs);
   VkDevice dev_handle = vk_device_to_handle(device);
   const VkFenceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   VkResult result = vn_CreateFence(dev_handle, &info, NULL, &state->prefix_fence);
   if (result != VK_SUCCESS)
      goto free_state;

   result = VK_ERROR_OUT_OF_HOST_MEMORY;
   if (mtx_init(&state->mutex, mtx_plain) != thrd_success)
      goto destroy_fence;
   if (cnd_init(&state->changed) != thrd_success)
      goto destroy_mutex;
   if (u_thread_create(&state->thread, vn_ordered_submit_worker, state) !=
       thrd_success)
      goto destroy_condition;

   queue->ordered_submit = state;
   return VK_SUCCESS;

destroy_condition:
   cnd_destroy(&state->changed);
destroy_mutex:
   mtx_destroy(&state->mutex);
destroy_fence:
   vn_DestroyFence(dev_handle, state->prefix_fence, NULL);
free_state:
   vk_free(alloc, state);
   return result;
}

/* The diagnostic uses ordinary, non-exported synchronization objects. The
 * application still owns the Vulkan object lifetimes until GPU completion.
 * pNext chains and aliases of the same renderer queue are outside the probe.
 */
static bool
vn_ordered_submit_supported(struct vn_queue *queue,
                            uint32_t count,
                            const VkSubmitInfo2 *batches,
                            VkFence fence)
{
   if (count != 1 || batches->pNext || batches->flags || !queue->can_feedback)
      return false;

   const struct vn_device *dev =
      vn_device_from_vk(queue->base.vk.base.device);
   for (uint32_t i = 0; i < dev->queue_count; i++) {
      if (&dev->queues[i] != queue && dev->queues[i].base.id == queue->base.id)
         return false;
   }

   if (fence && vn_fence_from_handle(fence)->is_external)
      return false;

   const VkSubmitInfo2 *batch = batches;
   for (uint32_t i = 0; i < batch->commandBufferInfoCount; i++) {
      if (batch->pCommandBufferInfos[i].pNext)
         return false;
   }
   for (uint32_t i = 0; i < batch->waitSemaphoreInfoCount; i++) {
      const VkSemaphoreSubmitInfo *wait = &batch->pWaitSemaphoreInfos[i];
      if (wait->pNext || vn_semaphore_from_handle(wait->semaphore)->is_external)
         return false;
   }
   for (uint32_t i = 0; i < batch->signalSemaphoreInfoCount; i++) {
      const VkSemaphoreSubmitInfo *signal = &batch->pSignalSemaphoreInfos[i];
      if (signal->pNext || vn_semaphore_from_handle(signal->semaphore)->is_external)
         return false;
   }
   return true;
}

static VkResult
vn_ordered_submit_prepare_job(struct vn_queue *queue, const VkSubmitInfo2 *batch,
                              VkFence fence, uint32_t prefix_command_count,
                              const struct vn_command_buffer *recorded, bool legacy,
                              struct list_head *jobs)
{
   struct vk_device *device = queue->base.vk.base.device;
   const VkAllocationCallbacks *alloc = &device->alloc;
   if (prefix_command_count && !vn_ordered_signals_end_batch(batch))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   if (recorded && batch->commandBufferInfoCount == UINT32_MAX)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   VK_MULTIALLOC(ma);
   struct vn_ordered_submit_job *job;
   VkSemaphoreSubmitInfo *waits, *signals;
   VkCommandBufferSubmitInfo *commands;
   vk_multialloc_add(&ma, &job, struct vn_ordered_submit_job, 1);
   vk_multialloc_add(&ma, &waits, VkSemaphoreSubmitInfo, batch->waitSemaphoreInfoCount);
   vk_multialloc_add(&ma, &signals, VkSemaphoreSubmitInfo, batch->signalSemaphoreInfoCount);
   vk_multialloc_add(&ma, &commands, VkCommandBufferSubmitInfo,
                     batch->commandBufferInfoCount + (recorded != NULL));
   if (!vk_multialloc_alloc(&ma, alloc, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE))
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   job->batch = *batch;
   job->fence = fence;
   job->prefix_command_count = prefix_command_count;
   job->legacy = legacy;
   /* Vulkan keeps the recording alive through the application's final completion. */
   job->cuts = recorded ? recorded->ordered_cuts : NULL;
   if (batch->waitSemaphoreInfoCount)
      typed_memcpy(waits, batch->pWaitSemaphoreInfos, batch->waitSemaphoreInfoCount);
   if (batch->signalSemaphoreInfoCount)
      typed_memcpy(signals, batch->pSignalSemaphoreInfos, batch->signalSemaphoreInfoCount);
   if (batch->commandBufferInfoCount)
      typed_memcpy(commands, batch->pCommandBufferInfos, batch->commandBufferInfoCount);
   if (recorded) {
      const uint32_t following = batch->commandBufferInfoCount - prefix_command_count;
      memmove(commands + prefix_command_count + 1, commands + prefix_command_count,
              following * sizeof(*commands));
      commands[prefix_command_count] = commands[prefix_command_count - 1];
      commands[prefix_command_count].commandBuffer = recorded->ordered_target;
      job->batch.commandBufferInfoCount++;
   }
   job->batch.pWaitSemaphoreInfos = waits;
   job->batch.pSignalSemaphoreInfos = signals;
   job->batch.pCommandBufferInfos = commands;
   list_addtail(&job->link, jobs);
   return VK_SUCCESS;
}

static VkResult
vn_ordered_submit_jobs(struct vn_queue *queue, struct list_head *jobs, VkResult result)
{
   const VkAllocationCallbacks *alloc = &queue->base.vk.base.device->alloc;

   if (result == VK_SUCCESS && !queue->ordered_submit)
      result = vn_ordered_submit_init(queue);

   if (result == VK_SUCCESS) {
      struct vn_ordered_submit *state = queue->ordered_submit;
      mtx_lock(&state->mutex);
      result = state->result;
      if (result == VK_SUCCESS) {
         list_splicetail(jobs, &state->jobs);
         cnd_signal(&state->changed);
      }
      mtx_unlock(&state->mutex);
   }
   if (result != VK_SUCCESS) {
      list_for_each_entry_safe(struct vn_ordered_submit_job, job, jobs, link) {
         list_del(&job->link);
         vk_free(alloc, job);
      }
   }
   return result;
}

static VkResult
vn_ordered_submit_enqueue(struct vn_queue *queue, const VkSubmitInfo2 *batch,
                          VkFence fence, uint32_t prefix_command_count,
                          const struct vn_command_buffer *recorded, bool legacy)
{
   struct list_head jobs;
   list_inithead(&jobs);
   const VkResult result = vn_ordered_submit_prepare_job(queue, batch, fence,
                                                          prefix_command_count, recorded, legacy, &jobs);
   return vn_ordered_submit_jobs(queue, &jobs, result);
}

static bool
vn_ordered_submit_has_suspended_rendering(const VkSubmitInfo2 *batch)
{
   for (uint32_t i = 0; i < batch->commandBufferInfoCount; ++i) {
      const struct vn_command_buffer *cmd =
         vn_command_buffer_from_handle(batch->pCommandBufferInfos[i].commandBuffer);
      if (cmd->builder.xfb_suspending)
         return true;
   }
   return false;
}

static VkResult
vn_ordered_submit_prepare_batch(struct vn_queue *queue, const VkSubmitInfo2 *batch,
                                VkFence fence, bool legacy, struct list_head *jobs)
{
   const struct vn_command_buffer *recorded = NULL;
   uint32_t first = 0, prefix = 0;
   VkSubmitInfo2 part = *batch;

   for (uint32_t i = 0; i < batch->commandBufferInfoCount; ++i) {
      const struct vn_command_buffer *cmd =
         vn_command_buffer_from_handle(batch->pCommandBufferInfos[i].commandBuffer);
      if (!cmd->builder.ordered_split)
         continue;

      if (recorded) {
         /* A native suspend/resume pair must stay in one physical batch.
          * Unsplit buffers between its endpoints need not record any work.
          */
         if (!first && vn_ordered_submit_has_suspended_rendering(batch))
            return VK_ERROR_FEATURE_NOT_PRESENT;
         /* Leave the intervening unsplit buffers after the earlier cut.
          * Application waits belong only to the first job and the
          * application signals and fence belong to the last one.
          */
         part.commandBufferInfoCount = i - first;
         part.signalSemaphoreInfoCount = 0;
         part.pSignalSemaphoreInfos = NULL;
         VkResult result = vn_ordered_submit_prepare_job(queue, &part, VK_NULL_HANDLE,
                                                         prefix, recorded, legacy, jobs);
         if (result != VK_SUCCESS)
            return result;

         first = i;
         part.pCommandBufferInfos = &batch->pCommandBufferInfos[first];
         part.waitSemaphoreInfoCount = 0;
         part.pWaitSemaphoreInfos = NULL;
      }
      recorded = cmd;
      prefix = i - first + 1;
   }

   part.commandBufferInfoCount = batch->commandBufferInfoCount - first;
   part.signalSemaphoreInfoCount = batch->signalSemaphoreInfoCount;
   part.pSignalSemaphoreInfos = batch->pSignalSemaphoreInfos;
   return vn_ordered_submit_prepare_job(queue, &part, fence, prefix, recorded, legacy, jobs);
}

static VkResult
vn_ordered_submit_group(struct vn_queue *queue, uint32_t count, const VkSubmitInfo2 *batches,
                        VkFence fence, bool legacy, bool *handled)
{
   *handled = false;
   for (uint32_t i = 0; i < count && !*handled; ++i) {
      for (uint32_t j = 0; j < batches[i].commandBufferInfoCount; ++j) {
         const struct vn_command_buffer *cmd =
            vn_command_buffer_from_handle(batches[i].pCommandBufferInfos[j].commandBuffer);
         if (cmd->builder.ordered_split) {
            *handled = true;
            break;
         }
      }
   }
   if (!*handled)
      return VK_SUCCESS;
   const struct vn_device *dev = vn_device_from_vk(queue->base.vk.base.device);
   if (dev->device_mask != 1)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   struct list_head jobs;
   list_inithead(&jobs);
   VkResult result = VK_SUCCESS;
   for (uint32_t i = 0; i < count && result == VK_SUCCESS; ++i) {
      const VkSubmitInfo2 *batch = &batches[i];
      /* Retain whole-batch dependencies across a physical split. A narrow
       * dependency may permit work in another batch to run before this one.
       */
      if (!vn_ordered_submit_supported(queue, 1, batch, fence) ||
          !vn_ordered_waits_whole_batch(batch) || !vn_ordered_signals_end_batch(batch)) {
         result = VK_ERROR_FEATURE_NOT_PRESENT;
         break;
      }
      result = vn_ordered_submit_prepare_batch(queue, batch, i == count - 1 ? fence : VK_NULL_HANDLE,
                                                legacy, &jobs);
   }
   /* Publish only after every batch has been validated and allocated. */
   const unsigned job_count = list_length(&jobs);
   result = vn_ordered_submit_jobs(queue, &jobs, result);
   if (result == VK_SUCCESS && count > 1)
      vn_log(dev->instance, "WINETONG_VENUS_QUEUE submit-group batches=%u api=%s", count,
             legacy ? "legacy" : "submit2");
   if (result == VK_SUCCESS && job_count > count)
      vn_log(dev->instance, "WINETONG_VENUS_QUEUE submit-shared-batch batches=%u jobs=%u api=%s",
             count, job_count, legacy ? "legacy" : "submit2");
   return result;
}

static VkResult
vn_ordered_normalize_legacy(const VkAllocationCallbacks *alloc, const VkSubmitInfo *source,
                            VkSubmitInfo2 *normalized, void **scratch)
{
   const VkTimelineSemaphoreSubmitInfo *timeline;
   if (!vn_ordered_legacy_chain(source, &timeline))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   VK_MULTIALLOC(ma);
   VkSemaphoreSubmitInfo *waits = NULL, *signals = NULL;
   VkCommandBufferSubmitInfo *commands = NULL;
   vk_multialloc_add(&ma, &waits, VkSemaphoreSubmitInfo, source->waitSemaphoreCount);
   vk_multialloc_add(&ma, &commands, VkCommandBufferSubmitInfo, source->commandBufferCount);
   vk_multialloc_add(&ma, &signals, VkSemaphoreSubmitInfo, source->signalSemaphoreCount);
   *scratch = vk_multialloc_alloc(&ma, alloc, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
   if (!*scratch && (source->waitSemaphoreCount || source->commandBufferCount || source->signalSemaphoreCount))
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   *normalized = vn_ordered_legacy_info(source, timeline, waits, commands, signals);
   return VK_SUCCESS;
}

static VkResult
vn_ordered_submit_legacy_group(struct vn_queue *queue, uint32_t count,
                               const VkSubmitInfo *batches, VkFence fence)
{
   const struct vn_device *dev = vn_device_from_vk(queue->base.vk.base.device);
   if (dev->device_mask != 1)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   VK_MULTIALLOC(ma);
   VkSubmitInfo2 *normalized;
   void **scratch;
   vk_multialloc_add(&ma, &normalized, VkSubmitInfo2, count);
   vk_multialloc_add(&ma, &scratch, void *, count);
   void *data = vk_multialloc_zalloc(&ma, alloc, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
   if (!data)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   VkResult result = VK_SUCCESS;
   for (uint32_t i = 0; i < count && result == VK_SUCCESS; ++i)
      result = vn_ordered_normalize_legacy(alloc, &batches[i], &normalized[i], &scratch[i]);
   if (result == VK_SUCCESS) {
      bool handled;
      result = vn_ordered_submit_group(queue, count, normalized, fence, true, &handled);
      assert(handled);
   }
   for (uint32_t i = 0; i < count; ++i)
      vk_free(alloc, scratch[i]);
   vk_free(alloc, data);
   return result;
}

static VkResult
vn_ordered_submit_legacy(struct vn_queue *queue, uint32_t count, const VkSubmitInfo *batches,
                         VkFence fence, bool *handled)
{
   *handled = false;
   if (VN_DEBUG(ORDERED_RECORD)) {
      for (uint32_t i = 0; i < count; ++i) {
         for (uint32_t j = 0; j < batches[i].commandBufferCount; ++j) {
            const struct vn_command_buffer *cmd =
               vn_command_buffer_from_handle(batches[i].pCommandBuffers[j]);
            if (!cmd->builder.ordered_split)
               continue;
            *handled = true;
            return vn_ordered_submit_legacy_group(queue, count, batches, fence);
         }
      }
   }
   const struct vn_device *dev = vn_device_from_vk(queue->base.vk.base.device);
   if (!queue->ordered_submit || count != 1 || dev->device_mask != 1)
      return VK_SUCCESS;

   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   VkSubmitInfo2 batch;
   void *data = NULL;
   VkResult result = vn_ordered_normalize_legacy(alloc, batches, &batch, &data);
   if (result == VK_ERROR_OUT_OF_HOST_MEMORY) {
      *handled = true;
      return result;
   }
   if (result == VK_SUCCESS && vn_ordered_submit_supported(queue, 1, &batch, fence)) {
      *handled = true;
      result = vn_ordered_submit_enqueue(queue, &batch, fence, 0, NULL, true);
   } else {
      result = VK_SUCCESS;
   }
   vk_free(alloc, data);
   return result;
}
