/* SPDX-License-Identifier: MIT */
#ifndef VN_GEOMETRY_CLIP_H
#define VN_GEOMETRY_CLIP_H

#include <vulkan/vulkan_core.h>

/* The length of the geometry shader's ClipDistance output, or zero. */
uint32_t vn_geometry_clip_count(const VkShaderModuleCreateInfo *source);

/*
 * Prepares positive clip distances in a Vertex or TessellationEvaluation
 * producer with no active ClipDistance or CullDistance declarations. VK_SUCCESS
 * returns owned pCode. VK_NOT_READY leaves the original module in use.
 */
VkResult vn_geometry_clip_seed(const VkShaderModuleCreateInfo *source,
                               uint32_t count,
                               VkShaderModuleCreateInfo *seeded);

#endif
