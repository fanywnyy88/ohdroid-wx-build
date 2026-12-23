/* SPDX-License-Identifier: MIT */
#ifndef VN_XFB_POSITION_H
#define VN_XFB_POSITION_H

#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

/* Returns the built-in Position member when it is the only accessed
 * member of a vertex output block. The returned variable is the block ID.
 */
bool vn_xfb_vertex_position_member(const VkShaderModuleCreateInfo *source, const char *entry,
                                   uint32_t *variable, uint32_t *member);

/* Decorate the existing Position output of a single-entry pre-raster shader. */
VkResult vn_xfb_mark_position(const VkShaderModuleCreateInfo *source, VkShaderStageFlagBits stage,
                             const char *entry, VkShaderModuleCreateInfo *marked);
/* Move the existing XFB position decorations to an ordinary output varying. */
VkResult vn_xfb_duplicate_geometry_position(const VkShaderModuleCreateInfo *source,
                                           const char *entry, uint32_t location,
                                           uint32_t component_limit,
                                           VkShaderModuleCreateInfo *duplicated);
struct vn_xfb_geometry_limits {
   uint32_t vertex_output, geometry_input, geometry_output, geometry_total_output;
};

/* Carry VS Position to the ordinary GS as a varying and capture the GS
 * position through a separate output. The built-in still drives rasterization. */
VkResult vn_xfb_bridge_ordinary_geometry(const VkShaderModuleCreateInfo *vertex, const char *vertex_entry,
                                        const VkShaderModuleCreateInfo *geometry, const char *geometry_entry,
                                        const struct vn_xfb_geometry_limits *limits, bool require_position_only,
                                        VkShaderModuleCreateInfo *vertex_out, VkShaderModuleCreateInfo *geometry_out,
                                        uint32_t *position_location);

/* Preserve application XFB outputs and carry the geometry Position input via a varying. */
VkResult vn_xfb_bridge_geometry_input(const VkShaderModuleCreateInfo *vertex, const char *vertex_entry,
                                     const VkShaderModuleCreateInfo *geometry, const char *geometry_entry,
                                     const struct vn_xfb_geometry_limits *limits,
                                     VkShaderModuleCreateInfo *vertex_out, VkShaderModuleCreateInfo *geometry_out,
                                     uint32_t *position_location);
bool vn_shader_has_cull_distance(const VkShaderModuleCreateInfo *source);
bool vn_shader_has_clip_distance(const VkShaderModuleCreateInfo *source);
enum vn_geometry_output_distance {
   VN_GEOMETRY_OUTPUT_CLIP_DISTANCE = 1u << 0,
   VN_GEOMETRY_OUTPUT_CULL_DISTANCE = 1u << 1,
};
/* Check the selected pre-raster entry's outputs, including interface members.
 * A shader can declare distance capabilities without having any such outputs. */
uint32_t vn_shader_output_distances(const VkShaderModuleCreateInfo *source,
                                    VkShaderStageFlagBits stage, const char *entry);
uint32_t vn_xfb_primitive_vertices(const VkShaderModuleCreateInfo *source,
                                   VkShaderStageFlagBits stage, const char *entry);

/* Connect Position to an equivalent location exported by an internal vertex shader. */
VkResult vn_xfb_link_position_input(const VkShaderModuleCreateInfo *geometry,
                                    const char *entry, uint32_t location,
                                    VkShaderModuleCreateInfo *linked);

/* Check the fragment inputs provided by Venus's tessellation replay vertex shader. */
bool vn_tess_fragment_inputs_supported(const VkShaderModuleCreateInfo *fragment, const char *entry);

/* VK_NOT_READY means the pipeline can use the original shader. */
VkResult vn_xfb_link_position(const VkShaderModuleCreateInfo *producer,
                              VkShaderStageFlagBits producer_stage,
                              const char *producer_entry,
                              const VkShaderModuleCreateInfo *geometry,
                              const char *geometry_entry,
                              uint32_t location_limit,
                              VkShaderModuleCreateInfo *linked,
                              uint32_t *location);

#endif
