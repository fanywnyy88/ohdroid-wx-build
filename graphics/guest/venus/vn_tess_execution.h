/* SPDX-License-Identifier: MIT */
#ifndef VN_TESS_EXECUTION_H
#define VN_TESS_EXECUTION_H

#include <stdbool.h>
#include <vulkan/vulkan.h>
#include "vn_clipping_statistics.h"
#include "vn_indirect_count.h"
#include "vn_tess_batch_layout.h"
#include "vn_tess_lower.h"
#include "vn_vertex_replay.h"

enum {
   VN_TESS_STATISTICS_COUNT = 11,
};

struct vn_tess_batch_statistics {
   uint32_t control, evaluation, unsupported, geometry_invocations;
   uint32_t clipping_input, clipping_output, domain_primitives;
};

struct vn_tess_geometry_statistics {
   uint64_t clipping_output;
   uint32_t valid, captured_bytes;
};

union vn_tess_draw_arguments {
   VkDrawIndexedIndirectCommand indexed;
   VkDrawIndirectCommand vertices;
};

struct vn_tess_vertex_window {
   uint32_t first, count;
};

static inline bool
vn_tess_draw_has_work(const union vn_tess_draw_arguments *source, bool indexed)
{
   return indexed ? source->indexed.indexCount && source->indexed.instanceCount :
      source->vertices.vertexCount && source->vertices.instanceCount;
}

/* The replay input kernel consumes one indexed form for all Vulkan draw
 * entry points. Non-indexed draws use an internal identity index sequence. */
static inline bool
vn_tess_replay_arguments(const union vn_tess_draw_arguments *source, bool indexed,
                         struct vn_tess_vertex_window window, uint32_t patch_control_points,
                         const uint16_t *indices, uint32_t index_count, VkDrawIndexedIndirectCommand *replay)
{
   if (indexed) {
      *replay = source->indexed;
   } else {
      const VkDrawIndirectCommand *draw = &source->vertices;
      if (draw->firstVertex < window.first || draw->firstVertex - window.first >= window.count)
         return false;
      *replay = (VkDrawIndexedIndirectCommand) {
         .indexCount = draw->vertexCount, .instanceCount = draw->instanceCount,
         .vertexOffset = draw->firstVertex - window.first, .firstInstance = draw->firstInstance,
      };
   }
   if (!patch_control_points || !replay->indexCount || replay->indexCount % patch_control_points ||
       replay->firstIndex >= index_count || replay->indexCount > index_count - replay->firstIndex)
      return false;

   for (uint32_t i = 0; i < replay->indexCount; i++) {
      const int64_t vertex = (int64_t)indices[replay->firstIndex + i] + replay->vertexOffset;
      if (vertex < 0 || vertex >= window.count)
         return false;
   }
   return true;
}

static inline bool
vn_tess_replay_fits_batch(const VkDrawIndexedIndirectCommand *draw, uint32_t patch_control_points,
                         uint32_t patch_limit, bool single_batch)
{
   if (!patch_control_points || !draw->indexCount || draw->indexCount % patch_control_points)
      return false;
   const uint32_t patches = draw->indexCount / patch_control_points;
   return patches <= patch_limit && (!single_batch || draw->instanceCount <= patch_limit / patches);
}

struct vn_tess_stream_cursors {
   uint32_t before, after, private_end;
};

/* Keep the host-produced indirect dispatch separate from the argument block
 * recorded at the command buffer cut.
 */
struct vn_tess_indirect {
   union vn_tess_draw_arguments original;
   VkDrawIndexedIndirectCommand batch;
   VkDispatchIndirectCommand dispatch;
   uint16_t indices[VN_TESS_INPUT_INDICES];
   float vertices[VN_TESS_INPUT_VERTICES][3];
   union vn_tess_draw_arguments fallback;
   struct vn_tess_batch_statistics counters;
   uint64_t geometry_stream[2];
   uint64_t stream_result[2]; /* Accumulated written and needed primitives. */
   struct vn_tess_stream_cursors stream_cursors;
   struct vn_tess_geometry_statistics geometry_statistics;
   uint64_t statistics[VN_TESS_STATISTICS_COUNT + 1];
   union vn_tess_draw_arguments capture;
};

/* The suffix uses this count to execute the original command on fallback.
 * Argument snapshots are packed into the same fixed window on every pass.
 */
struct vn_tess_count_indirect {
   struct vn_tess_indirect draw;
   uint32_t count;
   uint32_t draw_index;
   uint32_t base_instance;
   uint32_t force_native;
   struct vn_vertex_instance_capture_feedback instance_capture;
   uint8_t commands[VN_INDIRECT_COUNT_BATCH_SIZE * sizeof(VkDrawIndexedIndirectCommand)];
};

struct vn_tess_clip_dispatch {
   uint32_t depth_clip, vertices;
};

struct vn_tess_execution {
   VkDescriptorSetLayout set_layout, domain_set_layout;
   VkPipelineLayout layout, domain_layout, app_layout;
   VkPipeline input, control, domain, evaluation, statistics, raster, vertex_capture;
   struct vn_tess_clip_dispatch clip;
   struct vn_clipping_statistics_push geometry_clip;
   uint32_t geometry_patch_limit, geometry_primitives_per_invocation;
   uint32_t uniform_count;
   struct vn_tess_uniform uniforms[VN_TESS_MAX_UNIFORMS];
   uint32_t input_ftz, xfb_buffers, patch_control_points;
   uint32_t vertex_binding, vertex_stride, vertex_offset, vertex_binding_mask;
   VkDeviceSize vertex_capture_bytes;
   uint32_t stream_binding, stream_primitive_bytes, stream_patch_limit;
   uint32_t stream_primitives_per_invocation;
   VkDeviceSize stream_capture_bytes;
   bool dynamic_stride, replay_vertex, geometry, raster_discard, geometry_clip_supported;
   bool vertex_capture_single_batch;
};

struct vn_tess_batch {
   VkBuffer data, state, xfb_cursors;
   VkDeviceMemory data_memory, state_memory, xfb_cursor_memory;
   VkBuffer geometry_positions, stream_capture;
   VkDeviceMemory geometry_positions_memory, stream_capture_memory;
   VkDeviceSize geometry_position_bytes;
   VkDescriptorPool pool;
   VkQueryPool geometry_query;
   VkDescriptorSet descriptors, domain_descriptors, geometry_descriptors;
   struct vn_tess_vertex_window vertex_window;
   uint32_t geometry_patch_limit, geometry_primitive_bytes, geometry_primitives_per_invocation;
   uint32_t stream_binding, stream_primitive_bytes, stream_primitives_per_invocation;
   uint32_t draw_count, index_count, patch_control_points;
   VkDeviceSize input_offset, stream_capture_bytes, vertex_capture_bytes;
   bool indexed, vertex_capture_single_batch;
};

#endif
