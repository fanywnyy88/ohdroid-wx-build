/* SPDX-License-Identifier: MIT */
#ifndef VN_TESS_LOWER_H
#define VN_TESS_LOWER_H

#include <stdbool.h>
#include <vulkan/vulkan.h>
#include "vn_tess_batch_layout.h"

enum { VN_TESS_SCRATCH_BINDINGS = 3, VN_TESS_MAX_UNIFORMS = 16 };

struct vn_tess_uniform {
   uint32_t set, binding;
};

struct vn_tess_xfb_field {
   uint32_t binding, offset, stride;
};

struct vn_tess_lowered {
   VkShaderModuleCreateInfo control, evaluation;
   VkPrimitiveTopology topology;
   uint32_t input_control_points, uniform_count;
   struct vn_tess_uniform uniforms[VN_TESS_MAX_UNIFORMS];
   struct vn_tess_xfb_field xfb[VN_TESS_RASTER_VERTEX_VECTORS];
};

struct vn_tess_geometry {
   VkShaderModuleCreateInfo replay;
   VkPrimitiveTopology topology;
   uint32_t xfb_buffers, xfb_stride;
   uint32_t invocations;
   uint32_t max_vertices;
   bool patch_id;
};

/* The replay module owns new code only when patch_id is set. */
VkResult vn_tess_replay_geometry(const VkShaderModuleCreateInfo *source, const char *entry,
                                struct vn_tess_geometry *geometry);

/* Both compute entry points are named main. Release their code with free(). */
VkResult vn_tess_lower(const VkShaderModuleCreateInfo *control, const char *control_entry,
                       const VkShaderModuleCreateInfo *evaluation, const char *evaluation_entry,
                       uint32_t input_control_points, const struct vn_tess_geometry *geometry,
                       struct vn_tess_lowered *lowered);

/* Lower the vertex producer for the control shader's location 0 vec3 input.
 * Append remapped uniform bindings to the lowered pipeline on success.
 * The returned compute entry point is main. Release its code with free().
 */
VkResult vn_tess_lower_vertex(const VkShaderModuleCreateInfo *source, const char *entry,
                             struct vn_tess_lowered *lowered, VkShaderModuleCreateInfo *compute);

struct vn_vertex_capture_layout;
VkResult vn_tess_lower_vertex_captured(const VkShaderModuleCreateInfo *source, const char *entry,
                                      const struct vn_vertex_capture_layout *layout,
                                      struct vn_tess_lowered *lowered, VkShaderModuleCreateInfo *compute);

VkResult vn_tess_replay_xfb(const VkShaderModuleCreateInfo *source,
                            const struct vn_tess_xfb_field xfb[VN_TESS_RASTER_VERTEX_VECTORS],
                            VkShaderModuleCreateInfo *replay);

#endif
