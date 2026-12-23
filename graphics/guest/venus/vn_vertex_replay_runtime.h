/* SPDX-License-Identifier: MIT */
#ifndef VN_VERTEX_REPLAY_RUNTIME_H
#define VN_VERTEX_REPLAY_RUNTIME_H

#include "vn_common.h"
#include "vn_vertex_replay.h"

struct vn_vertex_replay_pipeline {
   VkPipeline compute;
   VkPipeline capture;
   VkPipeline index_capture;
   VkPipeline vertex_capture;
   VkPipeline instance_capture;
   VkPipelineLayout layout;
   VkPipelineLayout app_layout;
   uint32_t internal_set;
   uint32_t descriptor_sets;
   uint32_t words_per_vertex;
   uint32_t input_words_per_vertex;
   uint32_t position_word;
   bool primitive_restart;
   bool dynamic_restart;
   bool counted;
   bool optional;
   bool indirect_instance_restricted;
   bool can_batch_instances;
   bool per_vertex_inputs;
};

static inline uint32_t
vn_vertex_replay_capture_words(const struct vn_vertex_replay_pipeline *pipeline,
                               const struct vn_vertex_replay_draw *draw)
{
   return draw->indexed || pipeline->input_words_per_vertex ? pipeline->input_words_per_vertex + 1 : 0;
}

static inline bool
vn_vertex_replay_uses_restart(const struct vn_vertex_replay_pipeline *pipeline,
                             const struct vn_vertex_replay_draw *draw, bool dynamic_restart)
{
   return draw->indexed && (pipeline->dynamic_restart ? dynamic_restart : pipeline->primitive_restart);
}

struct vn_vertex_replay_binding {
   VkPipelineLayout layout;
   VkDescriptorSet set;
};

struct vn_vertex_replay_index {
   VkBuffer buffer;
   VkDeviceSize offset, size;
   VkIndexType type;
   bool bound, sized;
};

struct vn_vertex_replay_cmd {
   const struct vn_vertex_replay_pipeline *pipeline;
   struct vn_vertex_replay_job *jobs;
   struct vn_vertex_replay_binding bindings[MESA_VK_MAX_DESCRIPTOR_SETS];
   VkPipelineLayout tess_layout;
   uint32_t tess_bound_sets;
   struct vn_vertex_replay_index index;
};

struct vn_vertex_replay_job {
   struct vn_vertex_replay_job *next;
   VkBuffer buffer;
   VkDeviceMemory memory;
   VkDescriptorPool pool;
   VkDescriptorSet set;
   VkDeviceSize size;
   bool used;
};

struct vn_device;
struct vn_command_buffer;

static inline VkDeviceSize
vn_vertex_restart_byte_offset(uint32_t word)
{
   return sizeof(struct vn_vertex_replay_draw) + (VkDeviceSize)word * sizeof(uint32_t);
}

VkResult vn_vertex_replay_device_init(struct vn_device *dev);
void vn_vertex_replay_device_fini(struct vn_device *dev);
void vn_vertex_replay_cmd_reset(struct vn_command_buffer *cmd, bool release);
void vn_vertex_replay_bind_sets(struct vn_vertex_replay_cmd *state,
                                VkPipelineLayout layout, uint32_t first,
                                uint32_t count, const VkDescriptorSet *sets);
VkResult vn_vertex_replay_prepare(struct vn_command_buffer *cmd,
                                  struct vn_vertex_replay_draw *draw,
                                  struct vn_vertex_restart_control *restart,
                                  struct vn_vertex_replay_job **out,
                                  bool *reuse_in_recording);

VkResult vn_vertex_replay_prepare_indirect(struct vn_command_buffer *cmd,
                                           const struct vn_vertex_replay_draw *draw,
                                           struct vn_vertex_indirect_control *control,
                                           struct vn_vertex_restart_control *restart,
                                           struct vn_vertex_replay_job **out,
                                           bool *reuse_in_recording);

VkResult vn_vertex_replay_prepare_indirect_with_inputs(struct vn_command_buffer *cmd,
                                                       const struct vn_vertex_replay_draw *draw,
                                                       struct vn_vertex_indirect_control *control,
                                                       bool split_capture, struct vn_vertex_restart_control *restart,
                                                       struct vn_vertex_replay_job **out,
                                                       bool *reuse_in_recording);

#endif
