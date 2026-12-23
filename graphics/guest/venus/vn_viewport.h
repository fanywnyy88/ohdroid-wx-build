/* SPDX-License-Identifier: MIT */
#ifndef VN_VIEWPORT_H
#define VN_VIEWPORT_H

#include <stdbool.h>
#include <vulkan/vulkan_core.h>

#include "vulkan/runtime/vk_limits.h"

/* Only modules whose rasterization uses the default viewport can go
 * through the host viewport-zero path.
 */
bool vn_viewport_uses_default(const VkShaderModuleCreateInfo *module);

/* std140 array of viewport transforms, indexed by the application's ViewportIndex. */
struct vn_viewport_transform {
   float xy[4];
   float clip[4];
   float depth[4];
};

struct vn_viewport_table {
   struct vn_viewport_transform views[MESA_VK_MAX_VIEWPORTS];
};

bool vn_viewport_build_table(struct vn_viewport_table *table, const VkViewport *host,
                             uint32_t count, const VkViewport *views, const VkRect2D *scissors);

/*
 * Lowers a single-entry vertex, tessellation evaluation or geometry module.
 * Uses binding in set for the viewport table. The caller provides the same
 * positive host viewport used to build the table, with depth range [0, 1].
 * The application supplies one stable ViewportIndex per primitive.
 *
 * Clip depth uses the Vulkan [0, w] convention. Active application
 * clip/cull distances, transform feedback and stream emission need separate
 * lowering. VK_SUCCESS returns owned pCode, VK_NOT_READY leaves source valid.
 */
VkResult vn_viewport_lower(const VkShaderModuleCreateInfo *source, uint32_t set,
                           uint32_t binding, VkShaderModuleCreateInfo *lowered);

#endif
