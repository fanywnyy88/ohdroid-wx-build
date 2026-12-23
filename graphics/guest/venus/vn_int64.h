/* SPDX-License-Identifier: MIT */
#ifndef VN_INT64_H
#define VN_INT64_H

#include <stdbool.h>
#include <vulkan/vulkan_core.h>

struct vn_int64_spec_map;

struct vn_shader_rewrite_options {
   bool int64;
   bool tess_isoline;
   bool tess_isoline_from_evaluation;
   bool scalar_block_layout;
   uint32_t geometry_clip_distances;
   bool viewport_mapping;
   uint32_t viewport_set;
};

/*
 * VK_SUCCESS returns an owned buffer (free with free()). VK_NOT_READY means
 * the module has no Int64 capability. VK_ERROR_FEATURE_NOT_PRESENT means it
 * uses an Int64 form the pass cannot lower safely. Resource blocks containing
 * vectors require scalarBlockLayout to be enabled on the compiling device.
 * spec_map, when provided, receives an optional owned specialization map.
 */
VkResult vn_int64_lower(const VkShaderModuleCreateInfo *source,
                        bool scalar_block_layout,
                        VkShaderModuleCreateInfo *lowered,
                        struct vn_int64_spec_map **spec_map);

struct vn_int64_stage_rewrite {
   struct vn_int64_stage_rewrite *next;
   VkShaderModuleCreateInfo module;
   VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_size;
   VkPipelineRobustnessCreateInfoEXT robustness;
   VkSpecializationInfo *specialization;
};

const VkShaderModuleCreateInfo *
vn_int64_inline_module(const VkPipelineShaderStageCreateInfo *stage);

VkResult vn_shader_rewrite_module(const VkShaderModuleCreateInfo *source,
                                 struct vn_shader_rewrite_options options,
                                 VkShaderModuleCreateInfo *module,
                                 struct vn_int64_spec_map **spec_map);

/* Keep the replacement alive until the pipeline command consumes stage. */
VkResult vn_shader_rewrite_stage(VkPipelineShaderStageCreateInfo *stage,
                                struct vn_shader_rewrite_options options,
                                const struct vn_int64_spec_map *module_spec_map,
                                struct vn_int64_stage_rewrite **replacement);

void vn_int64_free_stage_rewrites(struct vn_int64_stage_rewrite *rewrites);

#endif
