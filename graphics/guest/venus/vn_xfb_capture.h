/* SPDX-License-Identifier: MIT */
#ifndef VN_XFB_CAPTURE_H
#define VN_XFB_CAPTURE_H

#include "vn_common.h"
#include "vn_xfb_streams.h"
#include "vn_xfb_vertex.h"
#include "vk_limits.h"

struct vn_command_buffer;
struct vn_device;
struct vn_xfb_job;

enum { VN_XFB_BYTE_COUNT_PUSH_SIZE = 4 * sizeof(uint32_t) };

struct vn_xfb_device {
   VkPhysicalDeviceTransformFeedbackPropertiesEXT limits;
   VkDescriptorSetLayout set_layout;
   VkPipelineLayout layout;
   VkPipeline scatter;
};

struct vn_xfb_target {
   VkBuffer buffer;
   VkDeviceSize offset;
   VkDeviceSize size;
};

struct vn_xfb_query {
   VkQueryPool pool;
   uint32_t slot;
};

struct vn_xfb_execution_state {
   uint32_t positions[VN_XFB_STREAM_BUFFER_COUNT];
   struct vn_xfb_query_value queries[VN_XFB_STREAM_BUFFER_COUNT];
};

struct vn_xfb_capture {
   const struct vn_xfb_stream_layout *layout;
   VkPipeline pipeline;
   struct vn_xfb_vertex_state vertex;
   struct vn_xfb_job *jobs;
   struct vn_xfb_job *active_job;
   struct vn_xfb_target targets[VN_XFB_STREAM_BUFFER_COUNT];
   VkBuffer state;
   VkDeviceMemory state_memory;
   struct vn_xfb_query queries[VN_XFB_STREAM_BUFFER_COUNT];
   uint32_t query_mask;
   VkRenderingInfo rendering;
   VkRenderingAttachmentInfo colors[MESA_VK_MAX_COLOR_ATTACHMENTS];
   VkRenderingAttachmentInfo depth;
   VkRenderingAttachmentInfo stencil;
   VkPipelineStageFlags attachment_stages;
   VkAccessFlags attachment_writes;
   VkAccessFlags attachment_reads;
   bool can_restart_rendering;
   bool conditional;
   bool active;
   bool native_active;
};

struct vn_xfb_job {
   struct vn_xfb_job *next;
   VkBuffer buffers[4];
   VkDeviceMemory memory[4];
   VkDeviceSize record_size;
   VkDescriptorPool pool;
   VkDescriptorSet set;
   VkQueryPool native_query;
   struct vn_xfb_scatter_control control;
};

VkResult vn_xfb_device_init(struct vn_device *dev);
void vn_xfb_device_fini(struct vn_device *dev);
void vn_xfb_capture_reset(struct vn_command_buffer *cmd);
bool vn_xfb_prepare_rendering(struct vn_xfb_capture *capture, const VkRenderingInfo *info);
VkResult vn_xfb_prepare_job(struct vn_command_buffer *cmd, uint32_t count, uint32_t instances);
VkResult vn_xfb_prepare_indirect_job(struct vn_command_buffer *cmd, const struct vn_xfb_stream_layout *layout,
                                     uint32_t stream, struct vn_xfb_job **out);
VkResult vn_xfb_prepare_state(struct vn_command_buffer *cmd);
bool vn_xfb_counter_supported(VkBuffer buffer, VkDeviceSize offset, VkBufferUsageFlagBits transfer);

struct vn_primitive_shape {
   uint32_t first;
   uint32_t step;
};

struct vn_primitive_shape vn_primitive_shape(VkPrimitiveTopology topology, uint32_t patch_size);

/* Input assembly without primitive restart, for one instance. */
uint32_t vn_assembled_primitive_count(VkPrimitiveTopology topology, uint32_t count, uint32_t patch_size);

#endif
