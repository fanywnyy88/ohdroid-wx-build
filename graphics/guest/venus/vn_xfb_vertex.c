/* SPDX-License-Identifier: MIT */
#include "vn_xfb_vertex.h"

#include "vn_device.h"
#include "vn_entrypoints.h"
#include "vn_physical_device.h"
#include "vn_xfb_capture.h"
#include "vk_limits.h"

struct vn_xfb_vertex_stage {
   VkSpecializationInfo specialization;
   char *name;
};

struct vn_xfb_vertex_variant {
   struct vn_xfb_vertex_variant *next;
   VkPipeline pipeline;
   uint32_t strides[VN_XFB_VERTEX_BINDINGS];
};

struct vn_xfb_vertex_pipeline {
   VkGraphicsPipelineCreateInfo info;
   VkPipelineRenderingCreateInfo rendering;
   VkPipelineRobustnessCreateInfo robustness;
   VkPipelineRasterizationStateCreateInfo raster;
   VkPipelineRasterizationDepthClipStateCreateInfoEXT depth_clip;
   VkPipelineViewportStateCreateInfo viewport;
   VkPipelineViewportDepthClipControlCreateInfoEXT clip_control;
   VkPipelineMultisampleStateCreateInfo multisample;
   VkPipelineDepthStencilStateCreateInfo depth_stencil;
   VkPipelineColorBlendStateCreateInfo blend;
   VkFormat color_formats[MESA_VK_MAX_COLOR_ATTACHMENTS];
   VkPipelineColorBlendAttachmentState colors[MESA_VK_MAX_COLOR_ATTACHMENTS];
   VkViewport viewports[MESA_VK_MAX_VIEWPORTS];
   VkRect2D scissors[MESA_VK_MAX_VIEWPORTS];
   VkSampleMask sample_mask[2];
   VkPipelineInputAssemblyStateCreateInfo assembly;
   VkPipelineVertexInputStateCreateInfo vertex_input;
   VkPipelineVertexInputDivisorStateCreateInfo divisor;
   VkPipelineDynamicStateCreateInfo dynamic;
   VkPipelineShaderStageCreateInfo stages[3];
   struct vn_xfb_vertex_stage stage_data[3];
   VkVertexInputBindingDescription bindings[VN_XFB_VERTEX_BINDINGS];
   VkVertexInputAttributeDescription *attributes;
   VkVertexInputBindingDivisorDescription *divisors;
   VkDynamicState *dynamic_states;
   struct vn_xfb_vertex_variant *variants;
   bool dynamic_stride;
   mtx_t lock;
};

static void *
dup_array(const VkAllocationCallbacks *alloc, const void *data, size_t bytes)
{
   if (!bytes)
      return NULL;
   void *result = vk_alloc(alloc, bytes, VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (result)
      memcpy(result, data, bytes);
   return result;
}

void
vn_xfb_vertex_pipeline_destroy(struct vn_device *dev, struct vn_xfb_vertex_pipeline *pipeline)
{
   if (!pipeline)
      return;
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   while (pipeline->variants) {
      struct vn_xfb_vertex_variant *variant = pipeline->variants;
      pipeline->variants = variant->next;
      vn_DestroyPipeline(device, variant->pipeline, alloc);
      vk_free(alloc, variant);
   }
   for (uint32_t i = 0; i < ARRAY_SIZE(pipeline->stages); ++i) {
      vn_DestroyShaderModule(device, pipeline->stages[i].module, alloc);
      const struct vn_xfb_vertex_stage *data = &pipeline->stage_data[i];
      vk_free(alloc, (void *)data->specialization.pMapEntries);
      vk_free(alloc, (void *)data->specialization.pData);
      vk_free(alloc, data->name);
   }
   vk_free(alloc, pipeline->attributes);
   vk_free(alloc, pipeline->divisors);
   vk_free(alloc, pipeline->dynamic_states);
   mtx_destroy(&pipeline->lock);
   vk_free(alloc, pipeline);
}

static VkResult
copy_stage(struct vn_device *dev, struct vn_xfb_vertex_pipeline *pipeline,
           const VkPipelineShaderStageCreateInfo *info,
           const VkShaderModuleCreateInfo *code, uint32_t index)
{
   const VkShaderModuleCreateInfo *inline_code =
      vk_find_struct_const(info->pNext, SHADER_MODULE_CREATE_INFO);
   if ((info->pNext && (!inline_code || inline_code != info->pNext || inline_code->pNext)) ||
       !code->codeSize)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   VkPipelineShaderStageCreateInfo *stage = &pipeline->stages[index];
   struct vn_xfb_vertex_stage *data = &pipeline->stage_data[index];
   const VkSpecializationInfo *spec = info->pSpecializationInfo;
   data->name = dup_array(alloc, info->pName, strlen(info->pName) + 1);
   if (!data->name)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   if (spec) {
      data->specialization = (VkSpecializationInfo) {
         .mapEntryCount = spec->mapEntryCount,
         .dataSize = spec->dataSize,
         .pMapEntries = dup_array(alloc, spec->pMapEntries,
                                  spec->mapEntryCount * sizeof(*spec->pMapEntries)),
         .pData = dup_array(alloc, spec->pData, spec->dataSize),
      };
      if ((spec->mapEntryCount && !data->specialization.pMapEntries) ||
          (spec->dataSize && !data->specialization.pData))
         return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   *stage = *info;
   stage->pNext = NULL;
   stage->module = VK_NULL_HANDLE;
   stage->pName = data->name;
   stage->pSpecializationInfo = spec ? &data->specialization : NULL;
   return vn_CreateShaderModule(vn_device_to_handle(dev), code, alloc, &stage->module);
}

static bool
is_dynamic(const VkPipelineDynamicStateCreateInfo *info, VkDynamicState state)
{
   if (!info)
      return false;
   for (uint32_t i = 0; i < info->dynamicStateCount; ++i) {
      if (info->pDynamicStates[i] == state)
         return true;
   }
   return false;
}

static VkResult
copy_raster_state(struct vn_xfb_vertex_pipeline *pipeline, const VkGraphicsPipelineCreateInfo *info)
{
   const VkPipelineDynamicStateCreateInfo *dynamic = info->pDynamicState;
   const VkPipelineViewportStateCreateInfo *view = info->pViewportState;
   const VkPipelineMultisampleStateCreateInfo *samples = info->pMultisampleState;
   const VkPipelineColorBlendStateCreateInfo *blend = info->pColorBlendState;
   const VkPipelineDepthStencilStateCreateInfo *depth = info->pDepthStencilState;
   if ((view && (view->viewportCount > ARRAY_SIZE(pipeline->viewports) ||
                 view->scissorCount > ARRAY_SIZE(pipeline->scissors))) ||
       (samples && samples->pNext) || (depth && depth->pNext) ||
       (blend && (blend->pNext || blend->attachmentCount > ARRAY_SIZE(pipeline->colors))))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   for (const VkBaseInStructure *ext = info->pRasterizationState->pNext; ext; ext = ext->pNext) {
      switch (ext->sType) {
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT:
         pipeline->depth_clip = *(const VkPipelineRasterizationDepthClipStateCreateInfoEXT *)ext;
         pipeline->depth_clip.pNext = NULL;
         pipeline->raster.pNext = &pipeline->depth_clip;
         break;
      case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT:
         if (((const VkPipelineRasterizationStateStreamCreateInfoEXT *)ext)->rasterizationStream)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         break;
      default:
         return VK_ERROR_FEATURE_NOT_PRESENT;
      }
   }

   if (view) {
      pipeline->viewport = *view;
      const VkPipelineViewportDepthClipControlCreateInfoEXT *clip = view->pNext;
      if (clip) {
         if (clip->sType != VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT || clip->pNext)
            return VK_ERROR_FEATURE_NOT_PRESENT;
         pipeline->clip_control = *clip;
         pipeline->viewport.pNext = &pipeline->clip_control;
      }
      pipeline->viewport.pViewports = NULL;
      pipeline->viewport.pScissors = NULL;
      if (view->viewportCount && !is_dynamic(dynamic, VK_DYNAMIC_STATE_VIEWPORT) &&
          !is_dynamic(dynamic, VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT)) {
         memcpy(pipeline->viewports, view->pViewports, view->viewportCount * sizeof(*pipeline->viewports));
         pipeline->viewport.pViewports = pipeline->viewports;
      }
      if (view->scissorCount && !is_dynamic(dynamic, VK_DYNAMIC_STATE_SCISSOR) &&
          !is_dynamic(dynamic, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT)) {
         memcpy(pipeline->scissors, view->pScissors, view->scissorCount * sizeof(*pipeline->scissors));
         pipeline->viewport.pScissors = pipeline->scissors;
      }
      pipeline->info.pViewportState = &pipeline->viewport;
   }
   if (samples) {
      pipeline->multisample = *samples;
      pipeline->multisample.pSampleMask = NULL;
      if (samples->pSampleMask && !is_dynamic(dynamic, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT)) {
         const uint32_t count = DIV_ROUND_UP(samples->rasterizationSamples, 32);
         if (count > ARRAY_SIZE(pipeline->sample_mask))
            return VK_ERROR_FEATURE_NOT_PRESENT;
         memcpy(pipeline->sample_mask, samples->pSampleMask, count * sizeof(*pipeline->sample_mask));
         pipeline->multisample.pSampleMask = pipeline->sample_mask;
      }
      pipeline->info.pMultisampleState = &pipeline->multisample;
   }
   if (depth) {
      pipeline->depth_stencil = *depth;
      pipeline->info.pDepthStencilState = &pipeline->depth_stencil;
   }
   if (blend) {
      pipeline->blend = *blend;
      pipeline->blend.pAttachments = NULL;
      const bool dynamic_attachments = is_dynamic(dynamic, VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT) &&
         is_dynamic(dynamic, VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT) &&
         is_dynamic(dynamic, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT);
      if (blend->attachmentCount && !dynamic_attachments) {
         memcpy(pipeline->colors, blend->pAttachments, blend->attachmentCount * sizeof(*pipeline->colors));
         pipeline->blend.pAttachments = pipeline->colors;
      }
      pipeline->info.pColorBlendState = &pipeline->blend;
   }
   return VK_SUCCESS;
}

VkResult
vn_xfb_vertex_pipeline_create(struct vn_device *dev,
                             const VkGraphicsPipelineCreateInfo *info,
                             const VkShaderModuleCreateInfo *codes,
                             struct vn_xfb_vertex_pipeline **out)
{
   const VkPipelineVertexInputStateCreateInfo *vertex = info->pVertexInputState;
   const VkPipelineVertexInputDivisorStateCreateInfo *divisor = vertex ?
      vk_find_struct_const(vertex->pNext, PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO) : NULL;
   const VkPipelineRenderingCreateInfo *rendering =
      vk_find_struct_const(info->pNext, PIPELINE_RENDERING_CREATE_INFO);
   const VkPipelineRobustnessCreateInfo *robustness =
      vk_find_struct_const(info->pNext, PIPELINE_ROBUSTNESS_CREATE_INFO);
   const VkPipelineCreateFlags2CreateInfo *flags2 =
      vk_find_struct_const(info->pNext, PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
   const VkPipelineCreateFlags2 flags = flags2 ? flags2->flags : info->flags;
   const VkPipelineCreateFlags2 allowed_flags = VK_PIPELINE_CREATE_2_DISABLE_OPTIMIZATION_BIT |
      VK_PIPELINE_CREATE_2_ALLOW_DERIVATIVES_BIT | VK_PIPELINE_CREATE_2_DERIVATIVE_BIT;
   if (info->stageCount > ARRAY_SIZE(((struct vn_xfb_vertex_pipeline *)0)->stages) ||
       !vertex || !rendering || rendering->viewMask ||
       rendering->colorAttachmentCount > MESA_VK_MAX_COLOR_ATTACHMENTS ||
       !info->pInputAssemblyState || !info->pRasterizationState ||
       info->pInputAssemblyState->pNext ||
       (flags & ~allowed_flags) ||
       vertex->vertexBindingDescriptionCount > VN_XFB_VERTEX_BINDINGS ||
       (vertex->pNext && (!divisor || divisor != vertex->pNext || divisor->pNext)))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   for (const VkBaseInStructure *ext = info->pNext; ext; ext = ext->pNext) {
      if (ext->sType != VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO &&
          ext->sType != VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO &&
          ext->sType != VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO &&
          ext->sType != VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO)
         return VK_ERROR_FEATURE_NOT_PRESENT;
   }
   for (uint32_t i = 0; i < vertex->vertexBindingDescriptionCount; ++i) {
      if (vertex->pVertexBindingDescriptions[i].binding >= VN_XFB_VERTEX_BINDINGS)
         return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   struct vn_xfb_vertex_pipeline *pipeline =
      vk_zalloc(alloc, sizeof(*pipeline), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!pipeline)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   if (mtx_init(&pipeline->lock, mtx_plain) != thrd_success) {
      vk_free(alloc, pipeline);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   VkResult result = VK_ERROR_OUT_OF_HOST_MEMORY;
   pipeline->attributes = dup_array(alloc, vertex->pVertexAttributeDescriptions,
                                     vertex->vertexAttributeDescriptionCount * sizeof(*pipeline->attributes));
   if (vertex->vertexAttributeDescriptionCount && !pipeline->attributes)
      goto fail;
   const VkPipelineDynamicStateCreateInfo *dynamic = info->pDynamicState;
   const uint32_t dynamic_count = dynamic ? dynamic->dynamicStateCount : 0;
   if (dynamic_count) {
      pipeline->dynamic_states = dup_array(alloc, dynamic->pDynamicStates,
                                           dynamic_count * sizeof(*pipeline->dynamic_states));
      if (!pipeline->dynamic_states)
         goto fail;
   }
   if (divisor) {
      pipeline->divisor = *divisor;
      pipeline->divisors = dup_array(alloc, divisor->pVertexBindingDivisors,
                                      divisor->vertexBindingDivisorCount * sizeof(*pipeline->divisors));
      if (divisor->vertexBindingDivisorCount && !pipeline->divisors)
         goto fail;
      pipeline->divisor.pVertexBindingDivisors = pipeline->divisors;
   }
   for (uint32_t i = 0; i < info->stageCount; ++i) {
      result = copy_stage(dev, pipeline, &info->pStages[i], &codes[i], i);
      if (result != VK_SUCCESS)
         goto fail;
   }

   pipeline->rendering = *rendering;
   const bool rasterizes = !info->pRasterizationState->rasterizerDiscardEnable;
   pipeline->rendering.pColorAttachmentFormats = NULL;
   if (!rasterizes) {
      pipeline->rendering.colorAttachmentCount = 0;
      pipeline->rendering.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
      pipeline->rendering.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
   } else if (rendering->colorAttachmentCount) {
      memcpy(pipeline->color_formats, rendering->pColorAttachmentFormats,
             rendering->colorAttachmentCount * sizeof(*pipeline->color_formats));
      pipeline->rendering.pColorAttachmentFormats = pipeline->color_formats;
   }
   if (robustness) {
      pipeline->robustness = *robustness;
      pipeline->robustness.pNext = NULL;
   }
   pipeline->rendering.pNext = robustness ? &pipeline->robustness : NULL;
   pipeline->raster = *info->pRasterizationState;
   pipeline->raster.pNext = NULL;
   pipeline->assembly = *info->pInputAssemblyState;
   pipeline->vertex_input = *vertex;
   pipeline->vertex_input.pNext = divisor ? &pipeline->divisor : NULL;
   pipeline->vertex_input.pVertexAttributeDescriptions = pipeline->attributes;
   pipeline->vertex_input.pVertexBindingDescriptions = pipeline->bindings;
   for (uint32_t i = 0; i < vertex->vertexBindingDescriptionCount; ++i)
      pipeline->bindings[i] = vertex->pVertexBindingDescriptions[i];
   pipeline->dynamic = (VkPipelineDynamicStateCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .pDynamicStates = pipeline->dynamic_states,
   };
   for (uint32_t i = 0; i < dynamic_count; ++i) {
      const VkDynamicState state = dynamic->pDynamicStates[i];
      if (state == VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE)
         pipeline->dynamic_stride = true;
      else
         pipeline->dynamic_states[pipeline->dynamic.dynamicStateCount++] = state;
   }
   pipeline->info = (VkGraphicsPipelineCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &pipeline->rendering,
      .flags = flags & VK_PIPELINE_CREATE_2_DISABLE_OPTIMIZATION_BIT,
      .stageCount = info->stageCount, .pStages = pipeline->stages,
      .pVertexInputState = &pipeline->vertex_input, .pInputAssemblyState = &pipeline->assembly,
      .pRasterizationState = &pipeline->raster, .pDynamicState = &pipeline->dynamic,
      .layout = info->layout, .basePipelineIndex = -1,
   };
   if (rasterizes) {
      result = copy_raster_state(pipeline, info);
      if (result != VK_SUCCESS)
         goto fail;
   }
   *out = pipeline;
   return VK_SUCCESS;

fail:
   vn_xfb_vertex_pipeline_destroy(dev, pipeline);
   return result;
}

VkResult
vn_xfb_vertex_pipeline_get(struct vn_device *dev,
                           struct vn_xfb_vertex_pipeline *pipeline,
                           const struct vn_xfb_vertex_state *state, VkPipeline *out)
{
   const uint32_t count = pipeline->vertex_input.vertexBindingDescriptionCount;
   uint32_t strides[VN_XFB_VERTEX_BINDINGS] = { 0 };
   for (uint32_t i = 0; i < count; ++i) {
      const uint32_t binding = pipeline->bindings[i].binding;
      if (pipeline->dynamic_stride && !(state->stride_mask & (1u << binding)))
         return VK_ERROR_FEATURE_NOT_PRESENT;
      strides[i] = pipeline->dynamic_stride ? state->bindings[binding].stride : pipeline->bindings[i].stride;
   }
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   mtx_lock(&pipeline->lock);
   for (const struct vn_xfb_vertex_variant *variant = pipeline->variants; variant; variant = variant->next) {
      if (!memcmp(variant->strides, strides, count * sizeof(*strides))) {
         *out = variant->pipeline;
         mtx_unlock(&pipeline->lock);
         return VK_SUCCESS;
      }
   }
   struct vn_xfb_vertex_variant *variant =
      vk_zalloc(alloc, sizeof(*variant), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!variant) {
      mtx_unlock(&pipeline->lock);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   VkVertexInputBindingDescription bindings[VN_XFB_VERTEX_BINDINGS];
   for (uint32_t i = 0; i < count; ++i) {
      bindings[i] = pipeline->bindings[i];
      bindings[i].stride = strides[i];
      variant->strides[i] = strides[i];
   }
   VkPipelineVertexInputStateCreateInfo vertex = pipeline->vertex_input;
   vertex.pVertexBindingDescriptions = bindings;
   VkGraphicsPipelineCreateInfo info = pipeline->info;
   info.pVertexInputState = &vertex;
   VkResult result = vn_xfb_create_native_pipeline(dev, &info, &variant->pipeline);
   if (result == VK_SUCCESS) {
      variant->next = pipeline->variants;
      pipeline->variants = variant;
      *out = variant->pipeline;
   } else {
      vn_DestroyPipeline(vn_device_to_handle(dev), variant->pipeline, alloc);
      vk_free(alloc, variant);
   }
   mtx_unlock(&pipeline->lock);
   return result;
}

struct vn_xfb_indirect_pipeline {
   struct vn_xfb_vertex_pipeline *variants[VN_XFB_STREAM_BUFFER_COUNT];
   struct vn_xfb_stream_layout layouts[VN_XFB_STREAM_BUFFER_COUNT];
};

void
vn_xfb_indirect_pipeline_destroy(struct vn_device *dev, struct vn_xfb_indirect_pipeline *pipeline)
{
   if (!pipeline)
      return;
   for (uint32_t i = 0; i < ARRAY_SIZE(pipeline->variants); ++i)
      vn_xfb_vertex_pipeline_destroy(dev, pipeline->variants[i]);
   vk_free(&dev->base.vk.alloc, pipeline);
}

VkResult
vn_xfb_indirect_pipeline_create(struct vn_device *dev, const VkGraphicsPipelineCreateInfo *info,
                                const VkShaderModuleCreateInfo *codes, uint32_t geometry_index,
                                uint32_t stream_mask, struct vn_xfb_indirect_pipeline **out)
{
   const struct vk_features *features = &dev->base.vk.enabled_features;
   /* Multiple passes may repeat only the read-only pre-raster stages.
    * Clock reads could also differ between those passes.
    */
   if (info->stageCount > 3 || features->vertexPipelineStoresAndAtomics ||
       features->shaderSubgroupClock || features->shaderDeviceClock)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const VkPhysicalDeviceTransformFeedbackPropertiesEXT *limits = &dev->xfb->limits;
   const uint32_t stride = MIN3(limits->maxTransformFeedbackBufferDataStride,
                                limits->maxTransformFeedbackStreamDataSize,
                                limits->maxTransformFeedbackBufferDataSize);
   const uint32_t locations = dev->physical_device->base.vk.properties.maxGeometryOutputComponents / 4;
   struct vn_xfb_indirect_pipeline *pipeline = vk_zalloc(&dev->base.vk.alloc, sizeof(*pipeline),
                                                        VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!pipeline)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   VkResult result = VK_SUCCESS;
   while (stream_mask) {
      const uint32_t stream = u_bit_scan(&stream_mask);
      VkPipelineRasterizationStateCreateInfo raster = *info->pRasterizationState;
      if (stream)
         raster.rasterizerDiscardEnable = VK_TRUE;
      VkPipelineShaderStageCreateInfo stages[3];
      VkShaderModuleCreateInfo source[3];
      VkShaderModuleCreateInfo packed;
      result = vn_xfb_lower_point_stream(&codes[geometry_index], info->pStages[geometry_index].pName,
                                         locations, stride, stream, &packed, &pipeline->layouts[stream]);
      if (result != VK_SUCCESS)
         break;
      uint32_t count = 0;
      for (uint32_t i = 0; i < info->stageCount; ++i) {
         if (raster.rasterizerDiscardEnable && info->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT)
            continue;
         stages[count] = info->pStages[i];
         source[count++] = i == geometry_index ? packed : codes[i];
      }
      VkGraphicsPipelineCreateInfo native = *info;
      native.stageCount = count;
      native.pStages = stages;
      native.pRasterizationState = &raster;
      result = vn_xfb_vertex_pipeline_create(dev, &native, source, &pipeline->variants[stream]);
      free((void *)packed.pCode);
      if (result != VK_SUCCESS)
         break;
   }
   if (result == VK_SUCCESS)
      *out = pipeline;
   else
      vn_xfb_indirect_pipeline_destroy(dev, pipeline);
   return result;
}

VkResult
vn_xfb_indirect_pipeline_get(struct vn_device *dev, struct vn_xfb_indirect_pipeline *pipeline, uint32_t stream,
                             const struct vn_xfb_vertex_state *state, VkPipeline *out,
                             const struct vn_xfb_stream_layout **layout)
{
   *layout = &pipeline->layouts[stream];
   return vn_xfb_vertex_pipeline_get(dev, pipeline->variants[stream], state, out);
}
