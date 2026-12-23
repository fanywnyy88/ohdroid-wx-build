/* SPDX-License-Identifier: MIT */
#ifndef VN_XFB_VERTEX_H
#define VN_XFB_VERTEX_H

#include "vn_common.h"

#define VN_XFB_VERTEX_BINDINGS 32

struct vn_device;
struct vn_xfb_vertex_pipeline;
struct vn_xfb_stream_layout;
struct vn_xfb_indirect_pipeline;

struct vn_xfb_vertex_binding {
   VkBuffer buffer;
   VkDeviceSize offset;
   VkDeviceSize size;
   VkDeviceSize stride;
   bool sized;
};

struct vn_xfb_vertex_state {
   uint32_t stride_mask;
   struct vn_xfb_vertex_binding bindings[VN_XFB_VERTEX_BINDINGS];
};

VkResult vn_xfb_vertex_pipeline_create(struct vn_device *dev,
                                     const VkGraphicsPipelineCreateInfo *info,
                                     const VkShaderModuleCreateInfo *codes,
                                     struct vn_xfb_vertex_pipeline **out);
void vn_xfb_vertex_pipeline_destroy(struct vn_device *dev,
                                    struct vn_xfb_vertex_pipeline *pipeline);
VkResult vn_xfb_vertex_pipeline_get(struct vn_device *dev,
                                  struct vn_xfb_vertex_pipeline *pipeline,
                                  const struct vn_xfb_vertex_state *state,
                                  VkPipeline *out);

VkResult vn_xfb_create_native_pipeline(struct vn_device *dev,
                                      const VkGraphicsPipelineCreateInfo *info,
                                      VkPipeline *out);

VkResult vn_xfb_indirect_pipeline_create(struct vn_device *dev,
                                        const VkGraphicsPipelineCreateInfo *info,
                                        const VkShaderModuleCreateInfo *codes, uint32_t geometry_index,
                                        uint32_t stream_mask, struct vn_xfb_indirect_pipeline **out);
void vn_xfb_indirect_pipeline_destroy(struct vn_device *dev, struct vn_xfb_indirect_pipeline *pipeline);
VkResult vn_xfb_indirect_pipeline_get(struct vn_device *dev, struct vn_xfb_indirect_pipeline *pipeline,
                                     uint32_t stream, const struct vn_xfb_vertex_state *state,
                                     VkPipeline *out, const struct vn_xfb_stream_layout **layout);

#endif
