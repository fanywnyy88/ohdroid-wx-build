/* SPDX-License-Identifier: MIT */
#include "vn_xfb_capture.h"

#include "vn_command_buffer.h"
#include "vn_device.h"
#include "vn_entrypoints.h"
#include "vn_physical_device.h"
#include "vk_image.h"

static const uint32_t scatter_spv[] =
#include "vn_xfb_scatter.spv.h"
;

static const uint32_t byte_count_spv[] =
#include "vn_xfb_byte_count.spv.h"
;

static VkResult
create_xfb_pipeline(struct vn_device *dev, VkPipelineLayout layout,
                    const uint32_t *code, size_t size, VkPipeline *pipeline)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   const VkShaderModuleCreateInfo shader_info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code,
   };
   VkShaderModule shader;
   VkResult result = vn_CreateShaderModule(device, &shader_info, alloc, &shader);
   if (result != VK_SUCCESS)
      return result;
   const VkComputePipelineCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" },
      .layout = layout,
   };
   result = vn_CreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, alloc, pipeline);
   vn_DestroyShaderModule(device, shader, alloc);
   return result;
}

static VkResult
init_byte_count(struct vn_device *dev)
{
   const struct vn_physical_device *physical = dev->physical_device;
   /* The public Vulkan property remains the renderer's. DXVK submits this
    * command even when the renderer lacks native support. */
   const bool product = VN_DEBUG(XFB_INDIRECT) && vn_physical_device_is_maleoon_920(physical) &&
      !physical->base.vk.properties.transformFeedbackDraw;
   const bool statistics = dev->compute_statistics && dev->base.vk.enabled_features.pipelineStatisticsQuery;
   if (!dev->base.vk.enabled_features.transformFeedback || !dev->base.vk.enabled_features.dynamicRendering ||
       (!product && !statistics))
      return VK_SUCCESS;

   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   const VkDevice device = vn_device_to_handle(dev);
   const VkDescriptorSetLayoutBinding binding = {
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
   };
   const VkDescriptorSetLayoutCreateInfo set_layout = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1, .pBindings = &binding,
   };
   VkResult result = vn_CreateDescriptorSetLayout(device, &set_layout, alloc, &dev->xfb_byte_count_set_layout);
   if (result != VK_SUCCESS)
      return result;
   const VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, VN_XFB_BYTE_COUNT_PUSH_SIZE };
   const VkPipelineLayoutCreateInfo layout = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &dev->xfb_byte_count_set_layout,
      .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
   };
   result = vn_CreatePipelineLayout(device, &layout, alloc, &dev->xfb_byte_count_layout);
   if (result != VK_SUCCESS)
      return result;
   return create_xfb_pipeline(dev, dev->xfb_byte_count_layout, byte_count_spv, sizeof(byte_count_spv),
                              &dev->xfb_byte_count_pipeline);
}

VkResult
vn_xfb_device_init(struct vn_device *dev)
{
   VkResult result = init_byte_count(dev);
   if (result != VK_SUCCESS)
      return result;
   const struct vn_physical_device *physical = dev->physical_device;
   if (!VN_DEBUG(XFB_STREAMS) || !vn_physical_device_is_maleoon_920(physical) ||
       !dev->base.vk.enabled_features.transformFeedback ||
       !dev->base.vk.enabled_features.dynamicRendering ||
       physical->base.vk.properties.maxPerStageDescriptorStorageBuffers < 8)
      return VK_SUCCESS;

   VkPhysicalDeviceTransformFeedbackPropertiesEXT limits = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT,
   };
   VkPhysicalDeviceProperties2 properties = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &limits,
   };
   vn_GetPhysicalDeviceProperties2(vn_physical_device_to_handle((struct vn_physical_device *)physical),
                                   &properties);
   if (limits.maxTransformFeedbackStreams != 1 ||
       limits.maxTransformFeedbackBuffers < VN_XFB_STREAM_BUFFER_COUNT)
      return VK_SUCCESS;

   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   struct vn_xfb_device *xfb = vk_zalloc(alloc, sizeof(*xfb), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!xfb)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   dev->xfb = xfb;
   xfb->limits = limits;

   const VkDevice device = vn_device_to_handle(dev);
   VkDescriptorSetLayoutBinding bindings[8];
   for (uint32_t i = 0; i < ARRAY_SIZE(bindings); ++i) {
      bindings[i] = (VkDescriptorSetLayoutBinding) {
         .binding = i, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      };
   }
   const VkDescriptorSetLayoutCreateInfo set_layout = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = ARRAY_SIZE(bindings), .pBindings = bindings,
   };
   result = vn_CreateDescriptorSetLayout(device, &set_layout, alloc, &xfb->set_layout);
   if (result != VK_SUCCESS)
      return result;
   const VkPushConstantRange phase = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) };
   const VkPipelineLayoutCreateInfo pipeline_layout = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &xfb->set_layout,
      .pushConstantRangeCount = 1, .pPushConstantRanges = &phase,
   };
   result = vn_CreatePipelineLayout(device, &pipeline_layout, alloc, &xfb->layout);
   if (result != VK_SUCCESS)
      return result;
   return create_xfb_pipeline(dev, xfb->layout, scatter_spv, sizeof(scatter_spv), &xfb->scatter);
}

void
vn_xfb_device_fini(struct vn_device *dev)
{
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   const VkDevice device = vn_device_to_handle(dev);
   vn_DestroyPipeline(device, dev->xfb_byte_count_pipeline, alloc);
   vn_DestroyPipelineLayout(device, dev->xfb_byte_count_layout, alloc);
   vn_DestroyDescriptorSetLayout(device, dev->xfb_byte_count_set_layout, alloc);
   struct vn_xfb_device *xfb = dev->xfb;
   if (!xfb)
      return;
   vn_DestroyPipeline(device, xfb->scatter, alloc);
   vn_DestroyPipelineLayout(device, xfb->layout, alloc);
   vn_DestroyDescriptorSetLayout(device, xfb->set_layout, alloc);
   vk_free(alloc, xfb);
   dev->xfb = NULL;
}

static void
destroy_job(VkDevice device, const VkAllocationCallbacks *alloc, struct vn_xfb_job *job)
{
   vn_DestroyQueryPool(device, job->native_query, alloc);
   vn_DestroyDescriptorPool(device, job->pool, alloc);
   for (uint32_t i = 0; i < ARRAY_SIZE(job->buffers); ++i) {
      vn_DestroyBuffer(device, job->buffers[i], alloc);
      vn_FreeMemory(device, job->memory[i], alloc);
   }
   vk_free(alloc, job);
}

static bool
can_reload_attachment(const VkRenderingAttachmentInfo *attachment,
                      VkImageAspectFlagBits aspect)
{
   if (!attachment)
      return true;
   if (attachment->pNext || attachment->resolveMode != VK_RESOLVE_MODE_NONE)
      return false;
   if (!attachment->imageView || attachment->storeOp == VK_ATTACHMENT_STORE_OP_STORE)
      return true;
   /* A read-only depth or stencil aspect stays in memory without a store.
    * In particular, adding a store here can race a shader sampling the view.
    */
   return aspect != VK_IMAGE_ASPECT_COLOR_BIT &&
      attachment->storeOp == VK_ATTACHMENT_STORE_OP_NONE &&
      (attachment->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ||
       attachment->loadOp == VK_ATTACHMENT_LOAD_OP_NONE) &&
      vk_image_layout_is_read_only(attachment->imageLayout, aspect);
}

static const VkRenderingAttachmentInfo *
save_attachment(VkRenderingAttachmentInfo *out, const VkRenderingAttachmentInfo *source)
{
   if (!source)
      return NULL;
   *out = *source;
   if (out->imageView &&
       !(out->loadOp == VK_ATTACHMENT_LOAD_OP_NONE && out->storeOp == VK_ATTACHMENT_STORE_OP_NONE))
      out->loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
   return out;
}

bool
vn_xfb_prepare_rendering(struct vn_xfb_capture *capture, const VkRenderingInfo *info)
{
   if (info->flags || info->pNext || info->viewMask ||
       info->colorAttachmentCount > ARRAY_SIZE(capture->colors) ||
       !can_reload_attachment(info->pDepthAttachment, VK_IMAGE_ASPECT_DEPTH_BIT) ||
       !can_reload_attachment(info->pStencilAttachment, VK_IMAGE_ASPECT_STENCIL_BIT))
      return false;
   bool has_color = false;
   for (uint32_t i = 0; i < info->colorAttachmentCount; ++i) {
      const VkRenderingAttachmentInfo *color = &info->pColorAttachments[i];
      if (!can_reload_attachment(color, VK_IMAGE_ASPECT_COLOR_BIT))
         return false;
      save_attachment(&capture->colors[i], color);
      has_color |= color->imageView != VK_NULL_HANDLE;
   }
   capture->rendering = *info;
   capture->rendering.pColorAttachments = info->colorAttachmentCount ? capture->colors : NULL;
   capture->rendering.pDepthAttachment = save_attachment(&capture->depth, info->pDepthAttachment);
   capture->rendering.pStencilAttachment = save_attachment(&capture->stencil, info->pStencilAttachment);
   capture->attachment_stages = has_color ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : 0;
   capture->attachment_writes = has_color ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0;
   capture->attachment_reads = has_color ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT : 0;
   if ((info->pDepthAttachment && info->pDepthAttachment->imageView) ||
       (info->pStencilAttachment && info->pStencilAttachment->imageView)) {
      capture->attachment_stages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      capture->attachment_writes |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      capture->attachment_reads |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
   }
   return true;
}

void
vn_xfb_capture_reset(struct vn_command_buffer *cmd)
{
   struct vn_xfb_capture *capture = &cmd->xfb;
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   while (capture->jobs) {
      struct vn_xfb_job *job = capture->jobs;
      capture->jobs = job->next;
      destroy_job(device, alloc, job);
   }
   vn_DestroyBuffer(device, capture->state, alloc);
   vn_FreeMemory(device, capture->state_memory, alloc);
   memset(capture, 0, sizeof(*capture));
}

VkResult
vn_xfb_prepare_state(struct vn_command_buffer *cmd)
{
   struct vn_xfb_capture *capture = &cmd->xfb;
   if (capture->state)
      return VK_SUCCESS;

   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   VkBuffer state = VK_NULL_HANDLE;
   VkDeviceMemory memory = VK_NULL_HANDLE;
   VkResult result = vn_buffer_create_device_local(dev, alloc,
                                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                   sizeof(struct vn_xfb_execution_state), &state, &memory);
   if (result != VK_SUCCESS) {
      vn_DestroyBuffer(vn_device_to_handle(dev), state, alloc);
      vn_FreeMemory(vn_device_to_handle(dev), memory, alloc);
      return result;
   }

   capture->state = state;
   capture->state_memory = memory;
   return VK_SUCCESS;
}

bool
vn_xfb_counter_supported(VkBuffer handle, VkDeviceSize offset, VkBufferUsageFlagBits transfer)
{
   if (!handle)
      return true;
   const struct vn_buffer *buf = vn_buffer_from_handle(handle);
   return offset <= buf->size && buf->size - offset >= sizeof(uint32_t) &&
          (buf->xfb_counter_usage & transfer);
}

static VkResult
configure_targets(const struct vn_xfb_capture *capture, const struct vn_xfb_stream_layout *stream_layout,
                  const struct vk_properties *props,
                  struct vn_xfb_job *job, VkDescriptorBufferInfo *outputs)
{
   for (uint32_t i = 0; i < VN_XFB_STREAM_BUFFER_COUNT; ++i) {
      const struct vn_xfb_target *target = &capture->targets[i];
      const struct vn_xfb_stream_buffer *layout = &stream_layout->buffers[i];
      const struct vn_buffer *buffer = vn_buffer_from_handle(target->buffer);
      if (!buffer || !layout->stride_words)
         continue;
      if (!buffer->xfb_storage || target->offset >= buffer->size)
         return VK_ERROR_FEATURE_NOT_PRESENT;

      VkDeviceSize size = MIN2(target->size, buffer->size - target->offset);
      VkDeviceSize alignment = MAX2(props->minStorageBufferOffsetAlignment, 4);
      const VkDeviceSize aligned = target->offset & ~(alignment - 1);
      const VkDeviceSize bias = target->offset - aligned;
      if (bias + size > props->maxStorageBufferRange || !size)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      for (uint32_t j = 0; j < i; ++j) {
         const struct vn_xfb_target *other = &capture->targets[j];
         if (other->buffer == target->buffer && outputs[j].buffer &&
             other->offset < target->offset + size &&
             target->offset < outputs[j].offset + outputs[j].range)
            return VK_ERROR_FEATURE_NOT_PRESENT;
      }
      job->control.slots[i] = (struct vn_xfb_scatter_slot) {
         .stream = layout->stream, .stride = layout->stride_words,
         .base_word = bias / 4, .byte_range = size,
      };
      outputs[i] = (VkDescriptorBufferInfo) { target->buffer, aligned, bias + size };
   }
   for (uint32_t i = 0; i < stream_layout->field_count; ++i) {
      const struct vn_xfb_stream_field field = stream_layout->fields[i];
      if (outputs[field.buffer].buffer)
         job->control.fields[job->control.field_count++] = field;
   }
   return VK_SUCCESS;
}

static VkResult
allocate_job(struct vn_device *dev, const VkAllocationCallbacks *alloc, struct vn_xfb_job *job,
             const VkDescriptorBufferInfo *outputs)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkDeviceSize sizes[] = {
      job->record_size, sizeof(uint32_t),
      ((VkDeviceSize)job->control.record_capacity + job->control.group_count * 4) * sizeof(uint32_t),
      sizeof(struct vn_xfb_scatter_control),
   };
   const VkBufferUsageFlags usage[] = {
      VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT,
      VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT,
      0, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
   };
   for (uint32_t i = 0; i < ARRAY_SIZE(job->buffers); ++i) {
      VkResult result = vn_buffer_create_device_local(dev, alloc, usage[i] | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                       sizes[i], &job->buffers[i], &job->memory[i]);
      if (result != VK_SUCCESS)
         return result;
   }
   const VkDescriptorPoolSize storage = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8 };
   const VkDescriptorPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &storage,
   };
   VkResult result = vn_CreateDescriptorPool(device, &pool, alloc, &job->pool);
   if (result != VK_SUCCESS)
      return result;
   const VkDescriptorSetAllocateInfo set = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = job->pool, .descriptorSetCount = 1, .pSetLayouts = &dev->xfb->set_layout,
   };
   result = vn_AllocateDescriptorSets(device, &set, &job->set);
   if (result != VK_SUCCESS)
      return result;

   VkDescriptorBufferInfo infos[8];
   VkWriteDescriptorSet writes[8];
   for (uint32_t i = 0; i < ARRAY_SIZE(job->buffers); ++i)
      infos[i] = (VkDescriptorBufferInfo) { job->buffers[i], 0, sizes[i] };
   for (uint32_t i = 0; i < VN_XFB_STREAM_BUFFER_COUNT; ++i) {
      /* A statically used descriptor must be valid even with no writes. */
      infos[4 + i] = outputs[i].buffer ? outputs[i] : infos[2];
   }
   for (uint32_t i = 0; i < ARRAY_SIZE(writes); ++i) {
      writes[i] = (VkWriteDescriptorSet) {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = job->set,
         .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .pBufferInfo = &infos[i],
      };
   }
   vn_UpdateDescriptorSets(device, ARRAY_SIZE(writes), writes, 0, NULL);
   return VK_SUCCESS;
}

struct vn_primitive_shape
vn_primitive_shape(VkPrimitiveTopology topology, uint32_t patch_size)
{
   switch (topology) {
   case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
      return (struct vn_primitive_shape) { 1, 1 };
   case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
      return (struct vn_primitive_shape) { 2, 2 };
   case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
      return (struct vn_primitive_shape) { 2, 1 };
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
      return (struct vn_primitive_shape) { 3, 3 };
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:
      return (struct vn_primitive_shape) { 3, 1 };
   case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
      return (struct vn_primitive_shape) { 4, 4 };
   case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:
      return (struct vn_primitive_shape) { 4, 1 };
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY:
      return (struct vn_primitive_shape) { 6, 6 };
   case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY:
      return (struct vn_primitive_shape) { 6, 2 };
   case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
      return (struct vn_primitive_shape) { patch_size, patch_size };
   default:
      return (struct vn_primitive_shape) { 0, 0 };
   }
}

uint32_t
vn_assembled_primitive_count(VkPrimitiveTopology topology, uint32_t count, uint32_t patch_size)
{
   const struct vn_primitive_shape shape = vn_primitive_shape(topology, patch_size);
   return shape.step && count >= shape.first ? 1 + (count - shape.first) / shape.step : 0;
}

static VkDeviceSize
capture_size_limit(const struct vn_device *dev)
{
   const struct vk_properties *props = &dev->physical_device->base.vk.properties;
   return MIN3((VkDeviceSize)UINT32_MAX, props->maxStorageBufferRange,
               dev->xfb->limits.maxTransformFeedbackBufferSize);
}

static VkResult
prepare_job(struct vn_command_buffer *cmd, const struct vn_xfb_stream_layout *layout,
            uint32_t records, uint32_t query_mask, struct vn_xfb_job **out)
{
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const struct vk_properties *props = &dev->physical_device->base.vk.properties;
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_xfb_job *job = vk_zalloc(alloc, sizeof(*job), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!job)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   VkDescriptorBufferInfo outputs[VN_XFB_STREAM_BUFFER_COUNT] = { 0 };
   VkResult result = configure_targets(&cmd->xfb, layout, props, job, outputs);
   const bool indirect = records == 0;
   if (result == VK_SUCCESS && indirect) {
      uint32_t capacity = UINT32_MAX;
      for (uint32_t i = 0; i < VN_XFB_STREAM_BUFFER_COUNT; ++i) {
         const struct vn_xfb_scatter_slot *slot = &job->control.slots[i];
         if (slot->stride)
            capacity = MIN2(capacity, slot->byte_range / (4 * slot->stride));
      }
      /* Actual positions live on the GPU. The full range bounds all writes,
       * and scatter applies the remaining capacity at execution time.
       */
      records = capacity == UINT32_MAX ? 1 : MAX2(1, capacity);
   }
   const uint32_t stride = 4 * layout->record_words;
   const uint32_t groups = DIV_ROUND_UP(records, VN_XFB_SCATTER_GROUP_SIZE);
   if (result == VK_SUCCESS && (records > capture_size_limit(dev) / stride ||
       groups > props->maxComputeWorkGroupCount[0] ||
       ((VkDeviceSize)records + groups * 4) * sizeof(uint32_t) > props->maxStorageBufferRange))
      result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
   job->record_size = (VkDeviceSize)records * stride;
   job->control.record_words = layout->record_words;
   job->control.record_capacity = records;
   job->control.group_count = groups;
   job->control.query_mask = query_mask;
   if (result == VK_SUCCESS)
      result = allocate_job(dev, alloc, job, outputs);
   if (result == VK_SUCCESS && indirect && query_mask) {
      const VkQueryPoolCreateInfo query = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, .queryCount = 1,
      };
      if (!dev->xfb->limits.transformFeedbackQueries)
         result = VK_ERROR_FEATURE_NOT_PRESENT;
      else
         result = vn_CreateQueryPool(vn_device_to_handle(dev), &query, alloc, &job->native_query);
      job->control.native_query_stream = ffs(query_mask);
   }
   if (result != VK_SUCCESS) {
      destroy_job(vn_device_to_handle(dev), alloc, job);
      return result;
   }
   job->next = cmd->xfb.jobs;
   cmd->xfb.jobs = job;
   *out = job;
   return VK_SUCCESS;
}

VkResult
vn_xfb_prepare_job(struct vn_command_buffer *cmd, uint32_t count, uint32_t instances)
{
   struct vn_xfb_capture *capture = &cmd->xfb;
   const struct vn_xfb_stream_layout *layout = capture->layout;
   const struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   /* Multistream pipelines have a fixed topology and no tessellation.
    * Indexed primitive restart can only reduce the assembled primitive count.
    */
   const uint64_t primitives = (uint64_t)vn_assembled_primitive_count(layout->input_topology, count, 0) * instances;
   const uint64_t inputs = MAX2(1, primitives);
   const uint64_t max_per_input = (uint64_t)layout->max_vertices * layout->invocations;
   if (inputs > capture_size_limit(dev) / (4 * layout->record_words) / max_per_input)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   return prepare_job(cmd, layout, inputs * max_per_input, capture->query_mask, &capture->active_job);
}

VkResult
vn_xfb_prepare_indirect_job(struct vn_command_buffer *cmd, const struct vn_xfb_stream_layout *layout,
                           uint32_t stream, struct vn_xfb_job **out)
{
   return prepare_job(cmd, layout, 0, cmd->xfb.query_mask & (1u << stream), out);
}
