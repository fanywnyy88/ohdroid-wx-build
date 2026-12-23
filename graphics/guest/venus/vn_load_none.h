/* SPDX-License-Identifier: MIT */
#ifndef VN_LOAD_NONE_H
#define VN_LOAD_NONE_H

#include "vk_limits.h"
#include <vulkan/vulkan.h>

struct vn_command_buffer;

struct vn_load_none_rendering {
   VkRenderingInfo info;
   VkRenderingAttachmentInfo colors[MESA_VK_MAX_COLOR_ATTACHMENTS];
   VkRenderingAttachmentInfo depth;
   VkRenderingAttachmentInfo stencil;
};

void vn_load_none_reset(struct vn_command_buffer *cmd);

VkResult vn_load_none_prepare(struct vn_command_buffer *cmd, const VkRenderingInfo *info,
                             struct vn_load_none_rendering *rendering);

#endif
