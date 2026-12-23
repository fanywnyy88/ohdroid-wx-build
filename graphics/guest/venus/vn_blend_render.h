/* SPDX-License-Identifier: MIT */
#ifndef VN_BLEND_RENDER_H
#define VN_BLEND_RENDER_H

#include "vn_common.h"

struct vn_blend_render;
struct vn_blend_scratch;
struct vn_command_buffer;
struct vn_device;

struct vn_blend_command {
   struct vn_blend_scratch *scratch;
   struct vn_blend_scratch *render_target;
   VkRenderingInfo info;
   VkRenderingAttachmentInfo target;
   VkRenderingAttachmentInfo depth;
   VkRenderingAttachmentInfo stencil;
   uint32_t active_queries;
   bool pipeline;
   bool internal;
   bool eligible;
   bool transform_feedback;
   bool conditional;
};

VkResult vn_blend_render_init(struct vn_device *dev);
void vn_blend_render_fini(struct vn_device *dev);
void vn_blend_command_reset(struct vn_command_buffer *cmd);
bool vn_blend_image_storage(const struct vn_device *dev, const VkImageCreateInfo *info);
bool vn_blend_render_supports_format(const struct vn_device *dev, VkFormat format);
bool vn_blend_view_storage(const VkImageViewCreateInfo *info, VkFormat image_format);

const VkRenderingInfo *vn_blend_begin_rendering(struct vn_command_buffer *cmd,
                                                const VkRenderingInfo *info);
bool vn_blend_begin_draw(struct vn_command_buffer *cmd);
void vn_blend_end_draw(struct vn_command_buffer *cmd);

#endif
