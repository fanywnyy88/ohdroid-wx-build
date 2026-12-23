/* SPDX-License-Identifier: MIT */
#ifndef VN_COMPUTE_STATISTICS_RUNTIME_H
#define VN_COMPUTE_STATISTICS_RUNTIME_H

#include <stdbool.h>
#include <vulkan/vulkan.h>

#include "vn_clipping_statistics.h"

struct vn_command_buffer;
struct vn_device;
struct vn_query_pool;

struct vn_compute_statistics {
   VkDescriptorSetLayout set_layout;
   VkDescriptorSetLayout fragment_layout;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkPipeline restart_pipeline;
   VkPipeline draw_mask_pipeline;
   VkPipeline clipping_pipeline;
   bool geometry_output;
   bool clipping_input;
};

enum { VN_INDIRECT_DRAW_LIMIT = 128, VN_INDIRECT_DRAW_GROUP_SIZE = 64 };

struct vn_indirect_draw_scratch {
   struct vn_indirect_draw_scratch *next;
   VkBuffer buffer;
   VkDeviceMemory memory;
   VkDescriptorPool pool;
   VkDescriptorSet set;
};

enum vn_statistics_batch_type {
   VN_STATISTICS_DISPATCH,
   VN_STATISTICS_ASSEMBLY,
   VN_STATISTICS_GEOMETRY_OUTPUT,
   VN_STATISTICS_CLIPPING_OUTPUT,
   VN_STATISTICS_PACKED,
   VN_STATISTICS_VERTEX_REPLAY,
   VN_STATISTICS_RANGE_QUERY,
   VN_STATISTICS_VERTEX_REPLAY_CLIPPING,
};

enum vn_statistics_reduction {
   VN_STATISTICS_REDUCE_ASSEMBLY,
   VN_STATISTICS_REDUCE_RESTART,
   VN_STATISTICS_REDUCE_GEOMETRY_OUTPUT,
   VN_STATISTICS_REDUCE_PACKED,
   VN_STATISTICS_REDUCE_RANGE_QUERY,
   VN_STATISTICS_COPY_QUERY,
   VN_STATISTICS_REDUCE_VERTEX_REPLAY,
   VN_STATISTICS_REDUCE_VERTEX_REPLAY_CLIPPING,
};

struct vn_compute_statistics_batch {
   struct vn_compute_statistics_batch *next;
   struct vn_compute_statistics_batch *previous_batch;
   VkBuffer buffer;
   /* Borrowed from the recorded draw for VN_STATISTICS_PACKED. */
   VkBuffer packed_source;
   VkDeviceMemory memory;
   VkDescriptorPool pool;
   VkDescriptorSet set;
   VkQueryPool query_pool;
   VkQueryPipelineStatisticFlags captured_statistics;
   struct vn_clipping_statistics_push clipping;
   uint32_t count;
   enum vn_statistics_batch_type type;
   bool restart;
};

enum { VN_COMPUTE_STATISTICS_BATCH_SIZE = 64,
       VN_GEOMETRY_CAPTURE_STRIDE = 3 * 4 * sizeof(uint32_t) };

struct vn_compute_statistics_dispatch {
   VkDispatchIndirectCommand args;
   uint32_t local_invocations;
};

struct vn_statistics_draw {
   uint32_t first_primitive;
   uint32_t primitive_step;
   uint32_t count_slot;
   uint32_t draw_index;
   VkBool32 tessellation;
   uint32_t geometry_invocations;
   VkBool32 clipping_input;
};

struct vn_statistics_parameters {
   struct vn_compute_statistics_dispatch values[VN_COMPUTE_STATISTICS_BATCH_SIZE];
   struct vn_statistics_draw draws[VN_COMPUTE_STATISTICS_BATCH_SIZE];
   uint32_t tail;
};

struct vn_compute_statistics_push {
   uint32_t compute_word;
   uint32_t vertices_word;
   uint32_t primitives_word;
   uint32_t geometry_word;
   uint32_t clipping_word;
   uint32_t tcs_word;
   uint32_t count;
   uint32_t reduction;
};

struct vn_statistics_restart_push {
   uint32_t first;
   uint32_t byte_offset;
   uint32_t index_count;
   uint32_t index_size;
   uint32_t words;
};

struct vn_statistics_index {
   VkDescriptorBufferInfo descriptor;
   VkDeviceSize tail_offset;
   uint32_t tail_size;
   struct vn_statistics_restart_push push;
};

VkResult vn_compute_statistics_init(struct vn_device *dev);
void vn_compute_statistics_fini(struct vn_device *dev);
void vn_compute_statistics_reset(struct vn_command_buffer *cmd);
VkResult vn_indirect_draw_scratch_create(struct vn_command_buffer *cmd, VkDeviceSize size,
                                         VkDescriptorSetLayout set_layout, uint32_t storage_bindings,
                                         const struct vn_indirect_draw_scratch **out);
VkResult vn_compute_statistics_batch(struct vn_command_buffer *cmd, const struct vn_query_pool *pool,
                                    enum vn_statistics_batch_type type, VkQueryPipelineStatisticFlags captured_statistics,
                                    const struct vn_statistics_index *index,
                                    struct vn_compute_statistics_batch **out);
VkResult vn_compute_statistics_capture(struct vn_command_buffer *cmd, const struct vn_query_pool *pool,
                                      VkQueryPipelineStatisticFlags captured_statistics,
                                      const struct vn_clipping_statistics_push *clipping,
                                      struct vn_compute_statistics_batch **out);
VkResult vn_compute_statistics_query_scratch(struct vn_command_buffer *cmd, VkDeviceSize size, VkBuffer *buffer);
VkResult vn_compute_statistics_copy_query(struct vn_command_buffer *cmd,
                                         const VkDescriptorBufferInfo *src,
                                         const VkDescriptorBufferInfo *dst,
                                         VkDescriptorSet *out);

VkResult vn_fragment_statistics_instrument(const VkShaderModuleCreateInfo *source, const char *entry_name,
                                         uint32_t set, VkShaderModuleCreateInfo *instrumented);
VkResult vn_fragment_statistics_pool_init(struct vn_device *dev, struct vn_query_pool *pool);
void vn_fragment_statistics_pool_fini(struct vn_device *dev, struct vn_query_pool *pool);
VkResult vn_fragment_statistics_set(struct vn_device *dev, struct vn_query_pool *pool,
                                  uint32_t query, VkDescriptorSet *out);

#endif
