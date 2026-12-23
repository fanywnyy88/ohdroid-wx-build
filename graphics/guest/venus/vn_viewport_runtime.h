/* SPDX-License-Identifier: MIT */
#ifndef VN_VIEWPORT_RUNTIME_H
#define VN_VIEWPORT_RUNTIME_H

#include "vn_viewport.h"

struct vn_command_buffer;
struct vn_device;
struct vn_viewport_chunk;

enum vn_viewport_mode {
   VN_VIEWPORT_STATIC,
   VN_VIEWPORT_DYNAMIC,
   VN_VIEWPORT_DYNAMIC_COUNT,
};

struct vn_viewport_pipeline {
   enum vn_viewport_mode viewport_mode, scissor_mode;
   bool depth_clamp;
   VkViewport viewports[MESA_VK_MAX_VIEWPORTS];
   VkRect2D scissors[MESA_VK_MAX_SCISSORS];
   uint32_t viewport_count, scissor_count;
};

VkResult vn_viewport_device_init(struct vn_device *dev);
void vn_viewport_device_fini(struct vn_device *dev);
void vn_viewport_command_reset(struct vn_command_buffer *cmd);
VkResult vn_viewport_command_table(struct vn_command_buffer *cmd,
                                    const struct vn_viewport_pipeline *pipeline,
                                    const VkViewport *host, VkDescriptorSet *set, uint32_t *offset);

#endif
