/* SPDX-License-Identifier: MIT */
#ifndef VN_VERTEX_REPLAY_H
#define VN_VERTEX_REPLAY_H

#include <stdbool.h>
#include <vulkan/vulkan_core.h>

enum { VN_VERTEX_REPLAY_LOCAL_SIZE = 16, VN_VERTEX_RESTART_LOCAL_SIZE = 64 };

/* The internal storage buffer starts with this header, followed by tightly
 * packed 32-bit shader outputs and then captured inputs in instance-major
 * order. Captured records start with VertexIndex. Dispatch uses X for
 * entries in draw order and Y for instances.
 */
struct vn_vertex_replay_draw {
   uint32_t vertex_count;
   uint32_t instance_count;
   uint32_t first_vertex; /* For indexed draws, the bits of vertexOffset. */
   uint32_t first_instance;
   uint32_t indexed;
   uint32_t restart_indices; /* Word offset of replay indices, or zero. */
   uint32_t capture_base; /* Fixed capture word offset, or zero for packed data. */
   uint32_t draw_index;
   uint32_t base_instance; /* Logical firstInstance before instance batching. */
   uint32_t shared_capture; /* One input record per draw vertex, shared by all instances. */
   uint32_t instance_capture_base; /* Separate per-instance input records, or zero. */
};

struct vn_vertex_indirect_commands {
   uint32_t capture[5];
   VkDispatchIndirectCommand dispatch;
   union {
      VkDrawIndirectCommand draw;
      VkDrawIndexedIndirectCommand draw_indexed;
   };
   uint32_t overflow;
   VkDispatchIndirectCommand restart_dispatch;
   union {
      VkDrawIndirectCommand fallback;
      VkDrawIndexedIndirectCommand fallback_indexed;
   };
   VkDrawIndirectCommand instance_capture;
};

struct vn_vertex_instance_capture_feedback {
   uint32_t written[2];
   uint32_t indices_written;
   uint32_t vertices[2];
};

struct vn_vertex_indirect_control {
   uint32_t commands;
   uint32_t max_records;
   uint32_t capture_base;
   uint32_t max_groups_x;
   uint32_t max_groups_y;
   uint32_t indexed;
   uint32_t draw_index;
   uint32_t restart_indices;
   uint32_t draw_index_from_buffer;
   uint32_t base_instance_from_buffer;
   uint32_t shared_capture;
   uint32_t instance_capture_base;
};

struct vn_vertex_replay_limits {
   uint32_t records;
   uint32_t groups_x, groups_y;
   uint32_t clip_capacity;
   VkPrimitiveTopology topology;
   uint64_t clip_amplification;
};

/* A zero limit leaves the original command intact. Each eligible batch
 * retains every vertex in its primitives and uses a non-wrapping range of
 * absolute instance indices.
 */
static inline uint32_t
vn_vertex_replay_batch_limit(const struct vn_vertex_replay_limits *limits,
                             uint32_t vertices, uint32_t instances, uint32_t first_instance,
                             uint32_t primitives_per_instance)
{
   if (!vertices || !instances || first_instance > UINT32_MAX - (instances - 1))
      return 0;
   const uint32_t groups_x = vertices / VN_VERTEX_REPLAY_LOCAL_SIZE +
                            (vertices % VN_VERTEX_REPLAY_LOCAL_SIZE != 0);
   if (groups_x > limits->groups_x)
      return 0;
   const uint32_t records = limits->records / vertices;
   uint32_t capacity = records < limits->groups_y ? records : limits->groups_y;
   if (primitives_per_instance && limits->clip_amplification) {
      const uint32_t clipping = limits->clip_capacity / limits->clip_amplification / primitives_per_instance;
      if (clipping < capacity)
         capacity = clipping;
   }
   return capacity;
}

/* Offsets are in uint32_t words following the draw header. The indirect draw
 * command is followed by a uint32_t used to find a valid fallback index.
 */
struct vn_vertex_restart_control {
   uint32_t raw;
   uint32_t fetch;
   uint32_t replay;
   uint32_t indirect;
   uint32_t marker;
   uint32_t emit_indices;
   uint32_t instance_capture; /* Scratch word for the secondary capture vertex count, or zero. */
};

struct vn_vertex_replay_shaders {
   VkShaderModuleCreateInfo compute;
   VkShaderModuleCreateInfo vertex;
   VkShaderModuleCreateInfo capture;
   VkShaderModuleCreateInfo vertex_capture;
   VkShaderModuleCreateInfo instance_capture;
   uint32_t words_per_vertex;
   uint32_t input_words_per_vertex;
   uint32_t position_word;
   uint32_t capture_output_components;
   uint32_t descriptor_sets;
   bool position_block;
};

enum { VN_VERTEX_CAPTURE_MAX_ATTRIBUTES = 32 };

struct vn_vertex_capture_input {
   uint32_t id, word, width;
};

struct vn_vertex_capture_layout {
   uint32_t count, words_per_record;
   struct vn_vertex_capture_input inputs[VN_VERTEX_CAPTURE_MAX_ATTRIBUTES];
};

/* Generate just the native fetch shader. Word zero is VertexIndex. The
 * remaining fields refer to the original module's SPIR-V variable IDs. */
VkResult vn_vertex_replay_capture_inputs(const VkShaderModuleCreateInfo *source, const char *entry_name,
                                         struct vn_vertex_capture_layout *layout,
                                         struct vn_vertex_replay_shaders *shaders);

VkResult vn_vertex_replay_writes_storage(const VkShaderModuleCreateInfo *source, bool *writes);

/* Generate the compute producer, read-only vertex consumer and transform
 * feedback shader for direct draws and direct indexed draws.
 * Counted replay requires a zeroed uint32_t after the last data word in the
 * bound buffer range. The compute producer increments it after each call.
 * The modules retain entry_name. The caller owns their pCode arrays.
 */
VkResult vn_vertex_replay_lower(const VkShaderModuleCreateInfo *source,
                                const char *entry_name,
                                uint32_t descriptor_set,
                                uint32_t binding, bool count_invocations,
                                struct vn_vertex_replay_shaders *shaders);

/* For static, unit-divisor vertex input the two optional captures use the
 * original attribute offsets in two separate record arrays. The instance
 * capture pipeline binds its selected attributes at vertex rate.
 */
VkResult vn_vertex_replay_lower_with_inputs(const VkShaderModuleCreateInfo *source,
                                            const char *entry_name,
                                            uint32_t descriptor_set, uint32_t binding,
                                            bool count_invocations,
                                            const VkPipelineVertexInputStateCreateInfo *inputs,
                                            struct vn_vertex_replay_shaders *shaders);

#endif
