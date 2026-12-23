/* SPDX-License-Identifier: MIT */

#include "compiler/spirv/spirv.h"
#include "vn_tess_lower.h"
#include "vn_tessellation_shaders.h"

static void
vn_tess_execution_destroy(struct vn_device *dev, struct vn_tess_execution *execution,
                          const VkAllocationCallbacks *alloc)
{
   if (!execution)
      return;
   const VkDevice device = vn_device_to_handle(dev);
   vn_DestroyPipeline(device, execution->raster, alloc);
   vn_DestroyPipeline(device, execution->vertex_capture, &dev->base.vk.alloc);
   vn_DestroyPipeline(device, execution->statistics, alloc);
   vn_DestroyPipeline(device, execution->evaluation, alloc);
   vn_DestroyPipeline(device, execution->domain, alloc);
   vn_DestroyPipeline(device, execution->control, alloc);
   vn_DestroyPipeline(device, execution->input, alloc);
   vn_DestroyPipelineLayout(device, execution->layout, alloc);
   vn_DestroyPipelineLayout(device, execution->domain_layout, alloc);
   vn_DestroyDescriptorSetLayout(device, execution->domain_set_layout, alloc);
   vn_DestroyDescriptorSetLayout(device, execution->set_layout, alloc);
   vk_free(alloc, execution);
}

#if VN_TESS_EXECUTION_FIXTURE_MATCH
static bool
vn_tess_module_matches_ftz(const VkShaderModuleCreateInfo *incoming,
                           const uint32_t *expected, size_t expected_size)
{
   const uint32_t *code = incoming->pCode;
   const size_t header_words = 5;
   const size_t candidate_words = incoming->codeSize / sizeof(uint32_t);
   const size_t expected_words = expected_size / sizeof(uint32_t);
   if (incoming->codeSize != expected_size + 6 * sizeof(uint32_t) ||
       memcmp(code, expected, header_words * sizeof(uint32_t)))
      return false;

   size_t reference = header_words;
   uint32_t entry = 0;
   bool capability = false, mode = false;
   for (size_t i = header_words; i < candidate_words;) {
      const uint32_t words = code[i] >> SpvWordCountShift;
      const uint32_t opcode = code[i] & SpvOpCodeMask;
      if (!words || words > candidate_words - i)
         return false;
      if (opcode == SpvOpCapability && words == 2 && code[i + 1] == SpvCapabilityDenormFlushToZero) {
         if (capability)
            return false;
         capability = true;
      } else if (opcode == SpvOpExecutionMode && words == 4 && code[i + 1] == entry &&
                 code[i + 2] == SpvExecutionModeDenormFlushToZero && code[i + 3] == 32) {
         if (mode || !entry)
            return false;
         mode = true;
      } else {
         if (words > expected_words - reference ||
             memcmp(code + i, expected + reference, words * sizeof(uint32_t)))
            return false;
         if (opcode == SpvOpEntryPoint)
            entry = code[i + 2];
         reference += words;
      }
      i += words;
   }
   return capability && mode && reference == expected_words;
}
#endif

static bool
vn_tess_vertex_matches(const VkShaderModuleCreateInfo *module, const char *entry, bool *ftz)
{
#if VN_TESS_EXECUTION_FIXTURE_MATCH
   const uint32_t *expected = vn_tess_source_vert;
   const size_t expected_size = sizeof(vn_tess_source_vert);
   /* The validated modules contain no specialization constants. */
   if (module->pCode && !strcmp(entry, "main")) {
      *ftz = false;
      if (module->codeSize == expected_size && !memcmp(module->pCode, expected, expected_size))
         return true;
      if (vn_tess_module_matches_ftz(module, expected, expected_size)) {
         *ftz = true;
         return true;
      }
   }
#endif
   return false;
}

static const char *
vn_tess_execution_source(const VkGraphicsPipelineCreateInfo *info,
                         const VkPipelineShaderStageCreateInfo **vertex,
                         const VkPipelineShaderStageCreateInfo **control,
                         const VkPipelineShaderStageCreateInfo **evaluation,
                         const VkPipelineShaderStageCreateInfo **geometry,
                         VkPipelineShaderStageCreateInfo *fragment, bool *dynamic_stride)
{
   const VkPipelineInputAssemblyStateCreateInfo *assembly = info->pInputAssemblyState;
   const VkPipelineVertexInputStateCreateInfo *input = info->pVertexInputState;
   const VkPipelineTessellationStateCreateInfo *tess = info->pTessellationState;
   const VkPipelineRenderingCreateInfo *rendering =
      vk_find_struct_const(info->pNext, PIPELINE_RENDERING_CREATE_INFO);
   if (!rendering || rendering->viewMask || info->renderPass ||
       !assembly || assembly->topology != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ||
       assembly->primitiveRestartEnable || !tess || !tess->patchControlPoints ||
       tess->patchControlPoints > VN_TESS_MAX_CONTROL_POINTS ||
       !info->pRasterizationState ||
       info->pRasterizationState->polygonMode != VK_POLYGON_MODE_FILL ||
       !input || !input->vertexBindingDescriptionCount || !input->vertexAttributeDescriptionCount)
      return "pipeline-state";

   const VkPipelineTessellationDomainOriginStateCreateInfo *origin =
      vk_find_struct_const(tess->pNext, PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO);
   if (tess->pNext && (!origin || tess->pNext != origin || origin->pNext ||
                       origin->domainOrigin != VK_TESSELLATION_DOMAIN_ORIGIN_UPPER_LEFT))
      return "domain-origin";
   for (const VkBaseInStructure *ext = info->pNext; ext; ext = ext->pNext) {
      if (ext->sType != VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO &&
          ext->sType != VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO &&
          ext->sType != VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO)
         return "pipeline-extension";
   }

   *dynamic_stride = false;
   const VkPipelineDynamicStateCreateInfo *dynamic = info->pDynamicState;
   for (uint32_t i = 0; dynamic && i < dynamic->dynamicStateCount; i++) {
      switch (dynamic->pDynamicStates[i]) {
      case VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE:
         *dynamic_stride = true;
         break;
      case VK_DYNAMIC_STATE_VIEWPORT:
      case VK_DYNAMIC_STATE_SCISSOR:
      case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT:
      case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT:
      case VK_DYNAMIC_STATE_CULL_MODE:
      case VK_DYNAMIC_STATE_FRONT_FACE:
      case VK_DYNAMIC_STATE_DEPTH_BIAS:
      case VK_DYNAMIC_STATE_DEPTH_BOUNDS:
      case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
      case VK_DYNAMIC_STATE_STENCIL_REFERENCE:
         break;
      default:
         return "dynamic-state";
      }
   }

   const bool discard = info->pRasterizationState->rasterizerDiscardEnable;
   VkShaderStageFlags stages = 0;
   for (uint32_t i = 0; i < info->stageCount; i++) {
      const VkPipelineShaderStageCreateInfo *stage = &info->pStages[i];
      switch (stage->stage) {
      case VK_SHADER_STAGE_VERTEX_BIT: {
         const VkShaderModuleCreateInfo *inline_code =
            vk_find_struct_const(stage->pNext, SHADER_MODULE_CREATE_INFO);
         if (stage->flags || stage->pNext != inline_code || (inline_code && inline_code->pNext))
            return "vertex-stage";
         *vertex = stage;
         break;
      }
      case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:
         *control = stage;
         break;
      case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:
         *evaluation = stage;
         break;
      case VK_SHADER_STAGE_GEOMETRY_BIT:
         *geometry = stage;
         break;
      case VK_SHADER_STAGE_FRAGMENT_BIT:
         /* Static rasterizer discard permits an unused fragment stage. */
         if (discard)
            continue;
         *fragment = *stage;
         break;
      default:
         return "shader-stage";
      }
      stages |= stage->stage;
   }
   const VkShaderStageFlags required = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
      VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | (discard ? VK_SHADER_STAGE_GEOMETRY_BIT : VK_SHADER_STAGE_FRAGMENT_BIT);
   if (stages != (required | (*geometry ? VK_SHADER_STAGE_GEOMETRY_BIT : 0)))
      return "pipeline-stages";
   if (!discard && !*geometry) {
      const VkShaderModuleCreateInfo code = vn_pipeline_stage_code(fragment);
      if (!vn_tess_fragment_inputs_supported(&code, fragment->pName))
         return "fragment-inputs";
   }
   return NULL;
}

static bool
vn_tess_packed_input(const VkPipelineVertexInputStateCreateInfo *input, bool dynamic_stride)
{
   const VkVertexInputBindingDescription *binding = input->pVertexBindingDescriptions;
   const VkVertexInputAttributeDescription *attribute = input->pVertexAttributeDescriptions;
   return input->vertexBindingDescriptionCount == 1 && input->vertexAttributeDescriptionCount == 1 &&
      binding->binding < VN_XFB_VERTEX_BINDINGS && binding->inputRate == VK_VERTEX_INPUT_RATE_VERTEX &&
      attribute->binding == binding->binding && !attribute->location && !(attribute->offset % sizeof(float)) &&
      attribute->format == VK_FORMAT_R32G32B32_SFLOAT && (dynamic_stride || !(binding->stride % sizeof(float)));
}

static uint32_t
vn_tess_capture_binding_mask(const VkPipelineVertexInputStateCreateInfo *input, bool *single_batch)
{
   const VkPipelineVertexInputDivisorStateCreateInfo *divisors =
      vk_find_struct_const(input->pNext, PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO);
   if ((input->pNext && (input->pNext != divisors || divisors->pNext)) ||
       input->vertexAttributeDescriptionCount > VN_VERTEX_CAPTURE_MAX_ATTRIBUTES)
      return 0;
   uint32_t declared = 0, instanced = 0, used = 0;
   for (uint32_t i = 0; i < input->vertexBindingDescriptionCount; i++) {
      const VkVertexInputBindingDescription *binding = &input->pVertexBindingDescriptions[i];
      if (binding->binding >= VN_XFB_VERTEX_BINDINGS ||
          (binding->inputRate != VK_VERTEX_INPUT_RATE_VERTEX && binding->inputRate != VK_VERTEX_INPUT_RATE_INSTANCE))
         return 0;
      declared |= BITFIELD_BIT(binding->binding);
      if (binding->inputRate == VK_VERTEX_INPUT_RATE_INSTANCE)
         instanced |= BITFIELD_BIT(binding->binding);
   }
   /* Unit divisors can advance firstInstance with each batch. A non-unit
    * divisor bases attribute fetch on the original firstInstance and phase. */
   for (uint32_t i = 0; divisors && i < divisors->vertexBindingDivisorCount; i++) {
      const VkVertexInputBindingDivisorDescription *entry = &divisors->pVertexBindingDivisors[i];
      if (entry->binding >= VN_XFB_VERTEX_BINDINGS || !(instanced & BITFIELD_BIT(entry->binding)))
         return 0;
      *single_batch |= entry->divisor != 1;
   }
   for (uint32_t i = 0; i < input->vertexAttributeDescriptionCount; i++) {
      const uint32_t binding = input->pVertexAttributeDescriptions[i].binding;
      if (binding >= VN_XFB_VERTEX_BINDINGS)
         return 0;
      used |= BITFIELD_BIT(binding);
   }
   return (used & ~declared) ? 0 : used;
}

static VkResult
vn_tess_compute_pipeline(struct vn_device *dev, VkPipelineCache cache, VkPipelineLayout layout,
                         const uint32_t *code, size_t code_size, const VkSpecializationInfo *specialization,
                         const VkAllocationCallbacks *alloc, VkPipeline *out)
{
   VkShaderModule module = VK_NULL_HANDLE;
   const VkShaderModuleCreateInfo shader = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = code_size, .pCode = code,
   };
   VkResult result = vn_create_shader_module(dev, &shader, alloc, &module);
   if (result != VK_SUCCESS)
      return result;
   const VkComputePipelineCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main", .pSpecializationInfo = specialization },
      .layout = layout,
   };
   result = vn_create_compute_pipelines(vn_device_to_handle(dev), cache, 1, &info, alloc, out, true);
   vn_destroy_shader_module(dev, module, alloc);
   return result;
}

static VkResult
vn_tess_compute_layout(VkDevice device, uint32_t storage_count, uint32_t uniform_count, uint32_t push_size,
                       const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *set_layout,
                       VkPipelineLayout *layout)
{
   VkDescriptorSetLayoutBinding bindings[4 + VN_TESS_MAX_UNIFORMS];
   const uint32_t count = storage_count + uniform_count;
   assert(count <= ARRAY_SIZE(bindings));
   for (uint32_t i = 0; i < count; i++) {
      bindings[i] = (VkDescriptorSetLayoutBinding) {
         i, i < storage_count ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
         1, VK_SHADER_STAGE_COMPUTE_BIT, NULL,
      };
   }
   const VkDescriptorSetLayoutCreateInfo set = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = count, .pBindings = bindings,
   };
   VkResult result = vn_CreateDescriptorSetLayout(device, &set, alloc, set_layout);
   if (result != VK_SUCCESS)
      return result;
   const VkPushConstantRange push = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = push_size };
   const VkPipelineLayoutCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = set_layout,
      .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
   };
   return vn_CreatePipelineLayout(device, &info, alloc, layout);
}

static void
vn_tess_geometry_capture_layout(const struct vk_properties *props, const VkGraphicsPipelineCreateInfo *info,
                                const struct vn_tess_geometry *geometry, uint32_t output_vertices,
                                struct vn_tess_execution *execution)
{
   enum { capture_budget = 8 * 1024 * 1024 };
   const uint64_t bytes_per_primitive = output_vertices * sizeof(float[4]);
   const uint64_t bytes = MIN3((uint64_t)capture_budget, props->maxTransformFeedbackBufferSize,
                               props->maxStorageBufferRange - 2 * sizeof(uint64_t));
   const uint64_t capacity = MIN2(bytes / bytes_per_primitive,
                                  (uint64_t)props->maxComputeWorkGroupCount[0] * VN_CLIPPING_GROUP_SIZE);
   /* Each GS invocation can emit at most one completed primitive per
    * vertex after the first vertices of its first strip. */
   const uint32_t domain_primitives = geometry->topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ?
      VN_TESS_MAX_DOMAIN_POINTS : VN_TESS_MAX_DOMAIN_INDICES /
      (geometry->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ? 2 : 3);
   const uint32_t per_invocation = geometry->max_vertices - output_vertices + 1;
   const uint64_t per_patch = (uint64_t)domain_primitives * geometry->invocations * per_invocation;
   const uint32_t patches = per_patch ? MIN2((uint64_t)VN_TESS_MAX_PATCHES, capacity / per_patch)
                                      : VN_TESS_MAX_PATCHES;
   if (!patches)
      return;

   const VkPipelineRasterizationStateCreateInfo *raster = info->pRasterizationState;
   const VkPipelineRasterizationDepthClipStateCreateInfoEXT *clip =
      vk_find_struct_const(raster->pNext, PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT);
   const VkPipelineViewportDepthClipControlCreateInfoEXT *depth = info->pViewportState ?
      vk_find_struct_const(info->pViewportState->pNext, PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT) : NULL;
   execution->geometry_clip = (struct vn_clipping_statistics_push) {
      .primitive_capacity = MAX2(1, patches * per_patch),
      .vertices_per_primitive = output_vertices,
      .count_word = VN_TESS_STATE_GS_CLIP_OUTPUT,
      .availability_word = VN_TESS_STATE_GS_CLIP_VALID,
      .flags = ((clip ? clip->depthClipEnable : !raster->depthClampEnable) ? VN_CLIPPING_DEPTH : 0) |
               ((depth && depth->negativeOneToOne) ? VN_CLIPPING_NEGATIVE_ONE_TO_ONE : 0) |
               (props->pointClippingBehavior == VK_POINT_CLIPPING_BEHAVIOR_USER_CLIP_PLANES_ONLY ?
                VN_CLIPPING_POINT_USER_PLANES_ONLY : 0),
   };
   execution->geometry_patch_limit = patches;
   execution->geometry_primitives_per_invocation = per_invocation;
}

static void
vn_tess_stream_capture_layout(const struct vk_properties *props, const struct vn_tess_geometry *geometry,
                              const char *entry, struct vn_tess_execution *execution)
{
   enum { capture_budget = 8 * 1024 * 1024 };
   if (util_bitcount(geometry->xfb_buffers) != 1 || !geometry->xfb_stride ||
       geometry->xfb_stride % sizeof(uint32_t) || geometry->xfb_stride > capture_budget)
      return;

   /* A discarded draw may be replayed privately when its geometry stage
    * has no external state or invocation-dependent extension capabilities.
    * The replay vertex shader reads only the generated per-patch inputs.
    */
   const uint32_t *code = geometry->replay.pCode;
   const uint32_t *end = code + geometry->replay.codeSize / sizeof(*code);
   for (const uint32_t *w = code + 5; w < end; w += w[0] >> SpvWordCountShift) {
      switch (w[0] & SpvOpCodeMask) {
      case SpvOpCapability:
         switch (w[1]) {
         case SpvCapabilityShader:
         case SpvCapabilityGeometry:
         case SpvCapabilityGeometryStreams:
         case SpvCapabilityTransformFeedback:
         /* DXVK declares ImageQuery even without an image binding. The
          * variable check below still excludes descriptor accesses. */
         case SpvCapabilityImageQuery:
         case SpvCapabilityClipDistance:
         case SpvCapabilityCullDistance:
         case SpvCapabilityVulkanMemoryModel:
         case SpvCapabilityDenormFlushToZero:
         case SpvCapabilityDenormPreserve:
         case SpvCapabilitySignedZeroInfNanPreserve:
         case SpvCapabilityRoundingModeRTE:
         case SpvCapabilityRoundingModeRTZ:
            break;
         default:
            return;
         }
         break;
      case SpvOpVariable:
         if (w[3] != SpvStorageClassInput && w[3] != SpvStorageClassOutput &&
             w[3] != SpvStorageClassPrivate && w[3] != SpvStorageClassFunction)
            return;
         break;
      default:
         break;
      }
   }

   const uint32_t vertices = vn_xfb_primitive_vertices(&geometry->replay, VK_SHADER_STAGE_GEOMETRY_BIT, entry);
   if (!vertices || geometry->max_vertices < vertices)
      return;
   const uint32_t per_invocation = geometry->max_vertices - vertices + 1;
   const uint32_t domain_primitives = geometry->topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ?
      VN_TESS_MAX_DOMAIN_POINTS : VN_TESS_MAX_DOMAIN_INDICES /
      (geometry->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ? 2 : 3);
   const uint32_t primitive_bytes = vertices * geometry->xfb_stride;
   const uint64_t per_patch = (uint64_t)domain_primitives * geometry->invocations * per_invocation * primitive_bytes;
   const uint64_t budget = MIN2((uint64_t)capture_budget, props->maxTransformFeedbackBufferSize);
   const uint32_t patches = MIN2((uint64_t)VN_TESS_MAX_PATCHES, budget / per_patch);
   if (!patches)
      return;
   execution->stream_binding = ffs(geometry->xfb_buffers) - 1;
   execution->stream_primitive_bytes = primitive_bytes;
   execution->stream_patch_limit = patches;
   execution->stream_primitives_per_invocation = per_invocation;
   execution->stream_capture_bytes = patches * per_patch;
}

static void
vn_tess_execution_create(struct vn_device *dev, VkPipelineCache cache,
                         const VkGraphicsPipelineCreateInfo *info, const VkAllocationCallbacks *allocator,
                         struct vn_pipeline *pipeline)
{
   if (info->stageCount < 4 || info->stageCount > 5 || !info->pTessellationState)
      return;
   if (!dev->base.vk.enabled_features.vulkanMemoryModel) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION pipeline-memory-model");
      return;
   }
   const VkPipelineCreateFlags2 flags = vn_pipeline_create_flags2(info->pNext, info->flags);
   if (flags & ~(uint64_t)(VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT |
                           VK_PIPELINE_CREATE_DERIVATIVE_BIT | VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT)) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION pipeline-flags=%" PRIu64, (uint64_t)flags);
      return;
   }
   const VkPipelineShaderStageCreateInfo *vertex_stage = NULL, *control = NULL, *evaluation = NULL, *geometry = NULL;
   VkPipelineShaderStageCreateInfo fragment;
   bool dynamic_stride;
   const char *mismatch = vn_tess_execution_source(info, &vertex_stage, &control, &evaluation, &geometry, &fragment,
                                                   &dynamic_stride);
   if (mismatch) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION pipeline-contract=%s", mismatch);
      return;
   }

   const VkPipelineVertexInputStateCreateInfo *vertex_input = info->pVertexInputState;
   const bool packed = vn_tess_packed_input(vertex_input, dynamic_stride);
   bool single_capture_batch = false;
   const uint32_t capture_bindings = packed ? 0 : vn_tess_capture_binding_mask(vertex_input, &single_capture_batch);
   if (!packed && (!capture_bindings || geometry || !info->pMultisampleState ||
                   info->pMultisampleState->rasterizationSamples != VK_SAMPLE_COUNT_1_BIT ||
                   !dev->base.vk.enabled_features.drawIndirectFirstInstance ||
                   !dev->base.vk.enabled_features.transformFeedback)) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION pipeline-contract=vertex-capture");
      return;
   }
   const VkShaderModuleCreateInfo control_source = vn_pipeline_stage_code(control);
   const VkShaderModuleCreateInfo evaluation_source = vn_pipeline_stage_code(evaluation);
   struct vn_tess_geometry replay_geometry = { 0 };
   const bool discard = info->pRasterizationState->rasterizerDiscardEnable;
   if (geometry) {
      const VkShaderModuleCreateInfo source = vn_pipeline_stage_code(geometry);
      if (!dev->base.vk.enabled_features.transformFeedback ||
          !dev->base.vk.enabled_features.drawIndirectFirstInstance ||
          (source.pNext && !geometry->module) || vn_xfb_shader_has_multistream(&source) ||
          vn_tess_replay_geometry(&source, geometry->pName, &replay_geometry) != VK_SUCCESS) {
         vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION geometry-interface");
         return;
      }
      if (!discard && replay_geometry.xfb_buffers) {
         if (replay_geometry.patch_id)
            free((void *)replay_geometry.replay.pCode);
         return;
      }
   }
   struct vn_tess_lowered lowered;
   VkResult result = vn_tess_lower(&control_source, control->pName, &evaluation_source, evaluation->pName,
                                  info->pTessellationState->patchControlPoints,
                                  geometry ? &replay_geometry : NULL, &lowered);
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = allocator ? allocator : &dev->base.vk.alloc;
   struct vn_tess_execution *execution = NULL;
   VkShaderModule geometry_shader = VK_NULL_HANDLE, raster_shader = VK_NULL_HANDLE;
   VkShaderModuleCreateInfo captured_geometry = { 0 }, linked_geometry = { 0 };
   VkShaderModuleCreateInfo lowered_input = { 0 };
   struct vn_vertex_replay_shaders capture_shaders = { 0 };
   struct vn_vertex_capture_layout capture_layout;
   if (result != VK_SUCCESS) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION shader-interface result=%d", result);
      goto fail;
   }
   const VkShaderModuleCreateInfo vertex_source = vn_pipeline_stage_code(vertex_stage);
   bool input_ftz = false;
   if (!packed) {
      result = vn_vertex_replay_capture_inputs(&vertex_source, vertex_stage->pName, &capture_layout, &capture_shaders);
      if (result == VK_SUCCESS)
         result = vn_tess_lower_vertex_captured(&vertex_source, vertex_stage->pName, &capture_layout, &lowered, &lowered_input);
   } else if (lowered.input_control_points != VN_TESS_FIXTURE_CONTROL_POINTS ||
              !vn_tess_vertex_matches(&vertex_source, vertex_stage->pName, &input_ftz)) {
      result = vn_tess_lower_vertex(&vertex_source, vertex_stage->pName, &lowered, &lowered_input);
   }
   if (result != VK_SUCCESS) {
      vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION vertex-interface result=%d", result);
      goto fail;
   }
   execution = vk_zalloc(alloc, sizeof(*execution), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!execution) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }
   const struct vk_properties *props = &dev->physical_device->base.vk.properties;
   if (!packed) {
      const VkDeviceSize bytes = VN_TESS_MAX_PATCHES * lowered.input_control_points *
         capture_layout.words_per_record * sizeof(uint32_t);
      if (bytes > props->maxTransformFeedbackBufferSize ||
          VN_TESS_CAPTURE_WORD * sizeof(uint32_t) + bytes > props->maxStorageBufferRange) {
         result = VK_ERROR_FEATURE_NOT_PRESENT;
         goto fail;
      }
      result = vn_create_vertex_replay_capture(dev, cache, info, vertex_stage, &capture_shaders,
                                               false, true, &execution->vertex_capture);
      if (result != VK_SUCCESS)
         goto fail;
      execution->vertex_binding_mask = capture_bindings;
      execution->vertex_capture_bytes = bytes;
      execution->vertex_capture_single_batch = single_capture_batch;
   }
   const uint32_t uniforms = lowered.uniform_count;
   if (uniforms > props->maxPerStageDescriptorUniformBuffers || uniforms > props->maxDescriptorSetUniformBuffers ||
       uniforms + VN_TESS_SCRATCH_BINDINGS > props->maxPerStageResources) {
      result = VK_ERROR_FEATURE_NOT_PRESENT;
      goto fail;
   }
   execution->app_layout = info->layout;
   execution->geometry = geometry != NULL;
   execution->raster_discard = discard;
   execution->uniform_count = uniforms;
   execution->patch_control_points = lowered.input_control_points;
   memcpy(execution->uniforms, lowered.uniforms, uniforms * sizeof(*lowered.uniforms));

   result = vn_tess_compute_layout(device, VN_TESS_SCRATCH_BINDINGS, uniforms, sizeof(struct vn_tess_clip_dispatch), alloc,
                                            &execution->set_layout, &execution->layout);
   if (result != VK_SUCCESS)
      goto fail;
   result = vn_tess_compute_layout(device, 4, 0, sizeof(struct vn_tess_domain_dispatch), alloc,
                                   &execution->domain_set_layout, &execution->domain_layout);
   if (result != VK_SUCCESS)
      goto fail;
   const bool replay_vertex = lowered_input.pCode != NULL;
   result = vn_tess_compute_pipeline(dev, cache, execution->layout,
                                    replay_vertex ? lowered_input.pCode : vn_tess_input_code,
                                    replay_vertex ? lowered_input.codeSize : sizeof(vn_tess_input_code),
                                    replay_vertex ? vertex_stage->pSpecializationInfo : NULL,
                                    alloc, &execution->input);
   if (result != VK_SUCCESS)
      goto fail;
   result = vn_tess_compute_pipeline(dev, cache, execution->domain_layout, vn_tess_domain_code,
                                    sizeof(vn_tess_domain_code), NULL, alloc, &execution->domain);
   if (result != VK_SUCCESS)
      goto fail;
   result = vn_tess_compute_pipeline(dev, cache, execution->layout, lowered.control.pCode, lowered.control.codeSize,
                                    control->pSpecializationInfo, alloc, &execution->control);
   if (result != VK_SUCCESS)
      goto fail;
   result = vn_tess_compute_pipeline(dev, cache, execution->layout, lowered.evaluation.pCode, lowered.evaluation.codeSize,
                                    evaluation->pSpecializationInfo, alloc, &execution->evaluation);
   if (result != VK_SUCCESS)
      goto fail;
   if (dev->compute_statistics && !geometry) {
      result = vn_tess_compute_pipeline(dev, cache, execution->layout, vn_tess_statistics_code,
                                        sizeof(vn_tess_statistics_code), NULL, alloc, &execution->statistics);
      if (result != VK_SUCCESS)
         goto fail;
   }

   VkShaderModuleCreateInfo vertex = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(vn_tess_raster_code), .pCode = vn_tess_raster_code,
   };
   for (uint32_t slot = 0; slot < ARRAY_SIZE(lowered.xfb); slot++) {
      const struct vn_tess_xfb_field *field = &lowered.xfb[slot];
      if (!field->stride)
         continue;
      if (field->binding >= VN_XFB_STREAM_BUFFER_COUNT || !dev->base.vk.enabled_features.transformFeedback) {
         result = VK_ERROR_FEATURE_NOT_PRESENT;
         goto fail;
      }
      execution->xfb_buffers |= BITFIELD_BIT(field->binding);
   }
   const bool evaluation_xfb = execution->xfb_buffers != 0;
   const uint32_t topology_vertices = lowered.topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ? 1 :
                                      lowered.topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ? 2 : 3;
   if (evaluation_xfb && util_bitcount(execution->xfb_buffers) == 1) {
      for (uint32_t slot = 0; slot < ARRAY_SIZE(lowered.xfb); slot++) {
         const struct vn_tess_xfb_field *field = &lowered.xfb[slot];
         if (field->stride && field->stride <= UINT32_MAX / topology_vertices) {
            execution->stream_binding = field->binding;
            execution->stream_primitive_bytes = topology_vertices * field->stride;
            break;
         }
      }
   }
   if (geometry) {
      if (replay_geometry.xfb_buffers >> VN_XFB_STREAM_BUFFER_COUNT) {
         result = VK_ERROR_FEATURE_NOT_PRESENT;
         goto fail;
      }
      execution->xfb_buffers = replay_geometry.xfb_buffers;
      if (discard && dev->compute_statistics)
         vn_tess_stream_capture_layout(props, &replay_geometry, geometry->pName, execution);
      const VkShaderModuleCreateInfo *code = &replay_geometry.replay;
      const uint32_t distances = discard ? 0 : vn_shader_output_distances(code, geometry->stage, geometry->pName);
      if (!discard && dev->compute_statistics && !(distances & VN_GEOMETRY_OUTPUT_CULL_DISTANCE)) {
         const uint32_t output_vertices = vn_xfb_primitive_vertices(code, geometry->stage, geometry->pName);
         if (output_vertices && replay_geometry.max_vertices >= output_vertices) {
            result = vn_xfb_mark_position(code, geometry->stage, geometry->pName, &captured_geometry);
            if (result < VK_SUCCESS)
               goto fail;
            if (result == VK_SUCCESS) {
               if (vn_physical_device_is_maleoon_920(dev->physical_device) &&
                   VN_TESS_GEOMETRY_POSITION_LOCATION < props->maxGeometryOutputComponents / 4) {
                  const uint32_t components = MIN2(props->maxGeometryOutputComponents,
                     props->maxGeometryTotalOutputComponents / replay_geometry.max_vertices);
                  VkShaderModuleCreateInfo duplicated;
                  result = vn_xfb_duplicate_geometry_position(&captured_geometry, geometry->pName,
                     VN_TESS_GEOMETRY_POSITION_LOCATION, components, &duplicated);
                  if (result < VK_SUCCESS)
                     goto fail;
                  if (result == VK_SUCCESS) {
                     free((void *)captured_geometry.pCode);
                     captured_geometry = duplicated;
                     vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION geometry-capture-varying=%u",
                            VN_TESS_GEOMETRY_POSITION_LOCATION);
                  }
               }
               code = &captured_geometry;
               vn_tess_geometry_capture_layout(props, info, &replay_geometry, output_vertices, execution);
               execution->geometry_clip_supported =
                  !distances && dev->compute_statistics->clipping_pipeline;
            }
         }
      }
      if (replay_geometry.patch_id) {
         vertex.pCode = vn_tess_geometry_code;
         vertex.codeSize = sizeof(vn_tess_geometry_code);
      }
      if (!evaluation_xfb && (execution->xfb_buffers || captured_geometry.pCode) &&
          VN_TESS_GEOMETRY_POSITION_LOCATION < props->maxGeometryInputComponents / 4) {
         /* The replay vertex stage owns both copies of Position. Keep the
          * geometry input on the ordinary varying path when XFB is enabled. */
         result = vn_xfb_link_position_input(code, geometry->pName, VN_TESS_GEOMETRY_POSITION_LOCATION,
                                             &linked_geometry);
         if (result < VK_SUCCESS)
            goto fail;
         if (result == VK_SUCCESS) {
            code = &linked_geometry;
            if (!replay_geometry.patch_id) {
               vertex.pCode = vn_tess_geometry_position_code;
               vertex.codeSize = sizeof(vn_tess_geometry_position_code);
            }
            vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION geometry-position=%u",
                   VN_TESS_GEOMETRY_POSITION_LOCATION);
         }
      }
      if (replay_geometry.patch_id || captured_geometry.pCode || linked_geometry.pCode) {
         result = vn_create_shader_module(dev, code, alloc, &geometry_shader);
         if (result != VK_SUCCESS)
            goto fail;
      }
   }
   if (evaluation_xfb) {
      const VkShaderModuleCreateInfo template = {
         .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
         .codeSize = sizeof(vn_tess_xfb_code), .pCode = vn_tess_xfb_code,
      };
      result = vn_tess_replay_xfb(&template, lowered.xfb, &vertex);
      if (result != VK_SUCCESS)
         goto fail;
   }
   result = vn_create_shader_module(dev, &vertex, alloc, &raster_shader);
   if (evaluation_xfb)
      free((void *)vertex.pCode);
   if (result != VK_SUCCESS)
      goto fail;
   const VkVertexInputBindingDescription binding = { 0, VN_TESS_RASTER_VERTEX_VECTORS * sizeof(float[4]),
                                                      VK_VERTEX_INPUT_RATE_VERTEX };
   const VkVertexInputAttributeDescription attributes[] = {
      { VN_TESS_RASTER_POSITION, 0, VK_FORMAT_R32G32B32A32_SFLOAT, VN_TESS_RASTER_POSITION * sizeof(float[4]) },
      { VN_TESS_RASTER_COLOR, 0, VK_FORMAT_R32G32B32A32_SFLOAT, VN_TESS_RASTER_COLOR * sizeof(float[4]) },
      { VN_TESS_RASTER_LOCATION_0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, VN_TESS_RASTER_LOCATION_0 * sizeof(float[4]) },
   };
   const VkPipelineVertexInputStateCreateInfo input = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding,
      .vertexAttributeDescriptionCount = ARRAY_SIZE(attributes), .pVertexAttributeDescriptions = attributes,
   };
   const VkPipelineInputAssemblyStateCreateInfo assembly = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = lowered.topology,
   };
   VkPipelineShaderStageCreateInfo replay_stage = geometry ? *geometry : fragment;
   if (geometry_shader) {
      if (!geometry->module) {
         const VkShaderModuleCreateInfo *inline_code = geometry->pNext;
         if (!inline_code || inline_code->sType != VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO) {
            result = VK_ERROR_FEATURE_NOT_PRESENT;
            goto fail;
         }
         replay_stage.pNext = inline_code->pNext;
      }
      replay_stage.module = geometry_shader;
   }
   const VkPipelineShaderStageCreateInfo stages[] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = raster_shader, .pName = "main" },
      replay_stage,
      geometry && !discard ? fragment : (VkPipelineShaderStageCreateInfo){ 0 },
   };
   VkPipelineRenderingCreateInfo render = *vk_find_struct_const(info->pNext, PIPELINE_RENDERING_CREATE_INFO);
   render.pNext = NULL;
   VkGraphicsPipelineCreateInfo raster = *info;
   raster.pNext = &render;
   raster.flags = flags & VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT;
   raster.stageCount = geometry && !discard ? 3 : 2;
   raster.pStages = stages;
   raster.pVertexInputState = &input;
   raster.pInputAssemblyState = &assembly;
   raster.pTessellationState = NULL;
   raster.basePipelineHandle = VK_NULL_HANDLE;
   raster.basePipelineIndex = -1;
   /* Raster replay consumes generated records with a fixed layout. Only
    * capture of the application's vertex inputs uses its dynamic stride. */
   const uint32_t count = dynamic_stride ? info->pDynamicState->dynamicStateCount : 0;
   STACK_ARRAY(VkDynamicState, raster_states, count);
   if (!raster_states) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }
   VkPipelineDynamicStateCreateInfo raster_dynamic;
   if (dynamic_stride) {
      raster_dynamic = *info->pDynamicState;
      raster_dynamic.dynamicStateCount = 0;
      raster_dynamic.pDynamicStates = raster_states;
      for (uint32_t i = 0; i < count; ++i) {
         const VkDynamicState state = info->pDynamicState->pDynamicStates[i];
         if (state != VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE)
            raster_states[raster_dynamic.dynamicStateCount++] = state;
      }
      raster.pDynamicState = raster_dynamic.dynamicStateCount ? &raster_dynamic : NULL;
   }
   result = vn_create_graphics_pipelines(device, cache, 1, &raster, alloc, &execution->raster, true, NULL);
   if (result == VK_SUCCESS && dev->compute_statistics)
      vn_pipeline_create_fragment_statistics(dev, cache, &raster, alloc,
                                             vn_pipeline_from_handle(execution->raster));
   STACK_ARRAY_FINISH(raster_states);
   if (result != VK_SUCCESS)
      goto fail;
   const VkPipelineRasterizationDepthClipStateCreateInfoEXT *clip =
      vk_find_struct_const(info->pRasterizationState->pNext, PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT);
   execution->clip.depth_clip = clip ? clip->depthClipEnable : !info->pRasterizationState->depthClampEnable;
   execution->clip.vertices = topology_vertices;
   execution->input_ftz = input_ftz;
   execution->replay_vertex = replay_vertex;
   execution->dynamic_stride = dynamic_stride;
   execution->vertex_binding = info->pVertexInputState->pVertexBindingDescriptions[0].binding;
   execution->vertex_stride = info->pVertexInputState->pVertexBindingDescriptions[0].stride;
   execution->vertex_offset = info->pVertexInputState->pVertexAttributeDescriptions[0].offset;
   pipeline->tess_execution = execution;
   vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION pipeline-ready topology=%u input-ftz=%u uniforms=%u vertex-shader=%u vertex-capture=%u",
          lowered.topology, execution->input_ftz, uniforms, execution->replay_vertex, !packed);
   goto cleanup;

fail:
   vn_log(dev->instance, "WINETONG_VENUS_TESSELLATION pipeline-create=%d", result);
   vn_tess_execution_destroy(dev, execution, alloc);
cleanup:
   if (raster_shader)
      vn_destroy_shader_module(dev, raster_shader, alloc);
   if (geometry_shader)
      vn_destroy_shader_module(dev, geometry_shader, alloc);
   if (replay_geometry.patch_id)
      free((void *)replay_geometry.replay.pCode);
   free((void *)captured_geometry.pCode);
   free((void *)linked_geometry.pCode);
   free((void *)capture_shaders.capture.pCode);
   free((void *)lowered_input.pCode);
   free((void *)lowered.control.pCode);
   free((void *)lowered.evaluation.pCode);
}
