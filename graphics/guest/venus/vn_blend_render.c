/* SPDX-License-Identifier: MIT */
#include "vn_blend_render.h"

#include "vn_command_buffer.h"
#include "vn_device.h"
#include "vn_entrypoints.h"
#include "vn_image.h"
#include "vn_physical_device.h"

static const uint32_t transfer_f16[] =
#include "vn_blend_transfer.spv.h"
;
static const uint32_t transfer_f32[] =
#include "vn_blend_transfer_f32.spv.h"
;
static const uint32_t transfer_unorm[] =
#include "vn_blend_transfer_unorm.spv.h"
;

enum { CHANNELS = 4, WORKGROUP = 8 };
static const struct {
   VkFormat format;
   const uint32_t *code;
   size_t size;
} formats[] = {
   { VK_FORMAT_R16G16B16A16_SFLOAT, transfer_f16, sizeof(transfer_f16) },
   { VK_FORMAT_R32G32B32A32_SFLOAT, transfer_f32, sizeof(transfer_f32) },
   { VK_FORMAT_R8G8B8A8_UNORM, transfer_unorm, sizeof(transfer_unorm) },
};

struct vn_blend_render {
   VkDescriptorSetLayout set_layout;
   VkPipelineLayout layout;
   VkPipeline transfers[ARRAY_SIZE(formats)];
};

struct vn_blend_scratch {
   struct vn_blend_scratch *next;
   VkImageView logical;
   VkImageView logical_storage;
   VkImage image;
   VkDeviceMemory memory;
   VkImageView storage;
   VkImageView channels[CHANNELS];
   VkDescriptorPool pool;
   VkDescriptorSet set;
   VkPipeline transfer;
   bool initialized;
};

struct transfer_area {
   VkOffset2D offset;
   VkExtent2D extent;
   uint32_t merge;
};

static struct vn_device *
cmd_device(struct vn_command_buffer *cmd)
{
   return vn_device_from_vk(cmd->base.vk.pool->base.device);
}

static VkPipeline
format_pipeline(const struct vn_device *dev, VkFormat format)
{
   if (dev->blend)
      for (unsigned i = 0; i < ARRAY_SIZE(formats); ++i)
         if (formats[i].format == format)
            return dev->blend->transfers[i];
   return VK_NULL_HANDLE;
}

bool
vn_blend_render_supports_format(const struct vn_device *dev, VkFormat format)
{
   return format_pipeline(dev, format) != VK_NULL_HANDLE;
}

static VkResult
create_transfer(struct vn_blend_render *render, VkDevice device,
                const VkAllocationCallbacks *alloc, unsigned index)
{
   const VkShaderModuleCreateInfo code = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = formats[index].size, .pCode = formats[index].code };
   VkShaderModule module;
   VkResult result = vn_CreateShaderModule(device, &code, alloc, &module);
   if (result != VK_SUCCESS)
      return result;
   const VkComputePipelineCreateInfo pipeline = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" },
      .layout = render->layout };
   result = vn_CreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, alloc, &render->transfers[index]);
   vn_DestroyShaderModule(device, module, alloc);
   return result;
}

VkResult
vn_blend_render_init(struct vn_device *dev)
{
   if (!VN_DEBUG(BLEND_PIPELINE))
      return VK_SUCCESS;

   const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
   if (dev->physical_device->base.vk.properties.maxColorAttachments < CHANNELS)
      return VK_SUCCESS;
   uint32_t supported = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(formats); ++i) {
      VkFormatProperties2 properties = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2 };
      vn_GetPhysicalDeviceFormatProperties2(vn_physical_device_to_handle(dev->physical_device),
                                           formats[i].format, &properties);
      if ((properties.formatProperties.optimalTilingFeatures & required) == required)
         supported |= 1u << i;
   }
   if (!supported)
      return VK_SUCCESS;

   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   struct vn_blend_render *render = vk_zalloc(alloc, sizeof(*render), VN_DEFAULT_ALIGN,
                                             VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!render)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   dev->blend = render;
   const VkDescriptorSetLayoutBinding bindings[] = {
      { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
      { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
   };
   const VkDescriptorSetLayoutCreateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = ARRAY_SIZE(bindings), .pBindings = bindings };
   VkResult result = vn_CreateDescriptorSetLayout(device, &set, alloc, &render->set_layout);
   if (result != VK_SUCCESS)
      return result;

   const VkPushConstantRange constants = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .size = sizeof(struct transfer_area) };
   const VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &render->set_layout,
      .pushConstantRangeCount = 1, .pPushConstantRanges = &constants };
   result = vn_CreatePipelineLayout(device, &layout, alloc, &render->layout);
   if (result != VK_SUCCESS)
      return result;

   for (unsigned i = 0; i < ARRAY_SIZE(formats); ++i) {
      if (!(supported & (1u << i)))
         continue;
      result = create_transfer(render, device, alloc, i);
      if (result != VK_SUCCESS)
         return result;
   }
   return VK_SUCCESS;
}

void
vn_blend_render_fini(struct vn_device *dev)
{
   struct vn_blend_render *render = dev->blend;
   if (!render)
      return;
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   for (unsigned i = 0; i < ARRAY_SIZE(render->transfers); ++i)
      vn_DestroyPipeline(device, render->transfers[i], alloc);
   vn_DestroyPipelineLayout(device, render->layout, alloc);
   vn_DestroyDescriptorSetLayout(device, render->set_layout, alloc);
   vk_free(alloc, render);
   dev->blend = NULL;
}

bool
vn_blend_image_storage(const struct vn_device *dev, const VkImageCreateInfo *info)
{
   const VkImageCreateFlags allowed = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
   if (!vn_blend_render_supports_format(dev, info->format) || info->imageType != VK_IMAGE_TYPE_2D ||
       info->tiling != VK_IMAGE_TILING_OPTIMAL || (info->flags & ~allowed) ||
       info->samples != VK_SAMPLE_COUNT_1_BIT || info->arrayLayers != 1 || info->mipLevels != 1 ||
       !(info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
       (info->usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT))
      return false;

   /* DXVK uses an explicit format list for resources with compatible RTVs. */
   const VkImageFormatListCreateInfo *list = info->pNext;
   if (!list)
      return true;
   if (list->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO || list->pNext)
      return false;
   for (uint32_t i = 0; i < list->viewFormatCount; i++) {
      if (list->pViewFormats[i] == info->format)
         return true;
   }
   return !list->viewFormatCount;
}

bool
vn_blend_view_storage(const VkImageViewCreateInfo *info, VkFormat image_format)
{
   const VkImageViewUsageCreateInfo *usage = info->pNext;
   if (usage && (usage->sType != VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO ||
                 usage->pNext || !(usage->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)))
      return false;
   const VkComponentMapping *components = &info->components;
   return !info->flags && info->viewType == VK_IMAGE_VIEW_TYPE_2D && info->format == image_format &&
      (components->r == VK_COMPONENT_SWIZZLE_IDENTITY || components->r == VK_COMPONENT_SWIZZLE_R) &&
      (components->g == VK_COMPONENT_SWIZZLE_IDENTITY || components->g == VK_COMPONENT_SWIZZLE_G) &&
      (components->b == VK_COMPONENT_SWIZZLE_IDENTITY || components->b == VK_COMPONENT_SWIZZLE_B) &&
      (components->a == VK_COMPONENT_SWIZZLE_IDENTITY || components->a == VK_COMPONENT_SWIZZLE_A);
}

static void
scratch_destroy(VkDevice device, const VkAllocationCallbacks *alloc,
                struct vn_blend_scratch *scratch)
{
   if (scratch->pool)
      vn_DestroyDescriptorPool(device, scratch->pool, alloc);
   for (unsigned i = 0; i < CHANNELS; ++i)
      vn_DestroyImageView(device, scratch->channels[i], alloc);
   vn_DestroyImageView(device, scratch->logical_storage, alloc);
   vn_DestroyImageView(device, scratch->storage, alloc);
   vn_DestroyImage(device, scratch->image, alloc);
   vn_FreeMemory(device, scratch->memory, alloc);
   vk_free(alloc, scratch);
}

void
vn_blend_command_reset(struct vn_command_buffer *cmd)
{
   if (cmd->blend.scratch) {
      const VkDevice device = vn_device_to_handle(cmd_device(cmd));
      const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
      while (cmd->blend.scratch) {
         struct vn_blend_scratch *entry = cmd->blend.scratch;
         cmd->blend.scratch = entry->next;
         scratch_destroy(device, alloc, entry);
      }
   }
   memset(&cmd->blend, 0, sizeof(cmd->blend));
}

static VkResult
scratch_setup(struct vn_device *dev, const VkAllocationCallbacks *alloc,
              const struct vn_image *logical, struct vn_blend_scratch *scratch)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkFormat format = logical->base.vk.format;
   scratch->transfer = format_pipeline(dev, format);
   const VkImageViewUsageCreateInfo storage_usage = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
      .usage = VK_IMAGE_USAGE_STORAGE_BIT };
   const VkImageViewCreateInfo logical_view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .pNext = &storage_usage, .image = vn_image_to_handle((struct vn_image *)logical),
      .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   VkResult result = vn_CreateImageView(device, &logical_view, alloc, &scratch->logical_storage);
   if (result != VK_SUCCESS)
      return result;
   const VkImageCreateInfo image = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = logical->base.vk.extent, .mipLevels = 1,
      .arrayLayers = CHANNELS, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT };
   result = vn_CreateImage(device, &image, alloc, &scratch->image);
   if (result != VK_SUCCESS)
      return result;
   const VkImageMemoryRequirementsInfo2 query = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
      .image = scratch->image };
   VkMemoryDedicatedRequirements dedicated = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
   VkMemoryRequirements2 requirements = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &dedicated };
   vn_GetImageMemoryRequirements2(device, &query, &requirements);
   const VkPhysicalDeviceMemoryProperties *properties = &dev->physical_device->memory_properties;
   const uint32_t allowed = requirements.memoryRequirements.memoryTypeBits;
   uint32_t local = 0;
   for (uint32_t i = 0; i < properties->memoryTypeCount; ++i)
      if (properties->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
         local |= 1u << i;
   if (!allowed)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   const VkMemoryDedicatedAllocateInfo dedicated_info = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .image = scratch->image };
   const uint32_t memory_types = (allowed & local) ? (allowed & local) : allowed;
   const VkMemoryAllocateInfo memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = dedicated.requiresDedicatedAllocation ? &dedicated_info : NULL,
      .allocationSize = requirements.memoryRequirements.size, .memoryTypeIndex = ffs(memory_types) - 1 };
   result = vn_AllocateMemory(device, &memory, alloc, &scratch->memory);
   if (result != VK_SUCCESS)
      return result;
   const VkBindImageMemoryInfo bind = { .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
      .image = scratch->image, .memory = scratch->memory };
   result = vn_BindImageMemory2(device, 1, &bind);
   if (result != VK_SUCCESS)
      return result;

   VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = scratch->image, .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, .format = format,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, CHANNELS } };
   result = vn_CreateImageView(device, &view, alloc, &scratch->storage);
   if (result != VK_SUCCESS)
      return result;
   view.viewType = VK_IMAGE_VIEW_TYPE_2D;
   view.subresourceRange.layerCount = 1;
   for (unsigned c = 0; c < CHANNELS; ++c) {
      view.subresourceRange.baseArrayLayer = c;
      result = vn_CreateImageView(device, &view, alloc, &scratch->channels[c]);
      if (result != VK_SUCCESS)
         return result;
   }
   const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 };
   const VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size };
   result = vn_CreateDescriptorPool(device, &pool, alloc, &scratch->pool);
   if (result != VK_SUCCESS)
      return result;
   const VkDescriptorSetAllocateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = scratch->pool, .descriptorSetCount = 1, .pSetLayouts = &dev->blend->set_layout };
   result = vn_AllocateDescriptorSets(device, &set, &scratch->set);
   if (result != VK_SUCCESS)
      return result;
   const VkDescriptorImageInfo views[] = {
      { .imageView = scratch->logical_storage, .imageLayout = VK_IMAGE_LAYOUT_GENERAL },
      { .imageView = scratch->storage, .imageLayout = VK_IMAGE_LAYOUT_GENERAL },
   };
   const VkWriteDescriptorSet writes[] = {
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = scratch->set,
        .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        .pImageInfo = &views[0] },
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = scratch->set,
        .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        .pImageInfo = &views[1] },
   };
   vn_UpdateDescriptorSets(device, ARRAY_SIZE(writes), writes, 0, NULL);
   return VK_SUCCESS;
}

static VkResult
get_scratch(struct vn_command_buffer *cmd, const struct vn_image *logical)
{
   for (struct vn_blend_scratch *entry = cmd->blend.scratch; entry; entry = entry->next) {
      if (entry->logical == cmd->blend.target.imageView) {
         cmd->blend.render_target = entry;
         return VK_SUCCESS;
      }
   }

   struct vn_device *dev = cmd_device(cmd);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_blend_scratch *entry = vk_zalloc(alloc, sizeof(*entry), VN_DEFAULT_ALIGN,
                                            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!entry)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   entry->logical = cmd->blend.target.imageView;
   const VkResult result = scratch_setup(dev, alloc, logical, entry);
   if (result != VK_SUCCESS) {
      scratch_destroy(vn_device_to_handle(dev), alloc, entry);
      return result;
   }
   entry->next = cmd->blend.scratch;
   cmd->blend.scratch = entry;
   cmd->blend.render_target = entry;
   return VK_SUCCESS;
}

static bool
can_reload_attachment(const VkRenderingAttachmentInfo *attachment)
{
   return !attachment || !attachment->imageView ||
      (!attachment->pNext && attachment->resolveMode == VK_RESOLVE_MODE_NONE &&
       attachment->storeOp == VK_ATTACHMENT_STORE_OP_STORE);
}

const VkRenderingInfo *
vn_blend_begin_rendering(struct vn_command_buffer *cmd, const VkRenderingInfo *info)
{
   struct vn_blend_command *blend = &cmd->blend;
   if (blend->internal)
      return info;
   blend->eligible = false;
   if (!cmd_device(cmd)->blend || info->pNext || info->flags ||
       info->viewMask || info->layerCount != 1 || info->colorAttachmentCount != 1 ||
       !can_reload_attachment(info->pDepthAttachment) ||
       !can_reload_attachment(info->pStencilAttachment))
      return info;
   const VkRenderingAttachmentInfo *target = info->pColorAttachments;
   const struct vn_image_view *view = vn_image_view_from_handle(target->imageView);
   if (!view || !view->blend_storage || !can_reload_attachment(target))
      return info;

   blend->eligible = true;
   blend->info = *info;
   blend->info.pDepthAttachment = NULL;
   blend->info.pStencilAttachment = NULL;
   blend->target = *target;
   blend->info.pColorAttachments = &blend->target;
   if (info->pDepthAttachment && info->pDepthAttachment->imageView) {
      blend->depth = *info->pDepthAttachment;
      blend->info.pDepthAttachment = &blend->depth;
   }
   if (info->pStencilAttachment && info->pStencilAttachment->imageView) {
      blend->stencil = *info->pStencilAttachment;
      blend->info.pStencilAttachment = &blend->stencil;
   }
   return &blend->info;
}

static void
reload_depth_stencil(VkCommandBuffer handle, struct vn_blend_command *blend)
{
   if (!blend->info.pDepthAttachment && !blend->info.pStencilAttachment)
      return;

   const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
   const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT };
   vn_CmdPipelineBarrier(handle, tests, tests, VK_DEPENDENCY_BY_REGION_BIT, 1, &barrier, 0, NULL, 0, NULL);
   blend->depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
   blend->stencil.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
}

static void
image_barrier(VkCommandBuffer cmd, VkImage image, uint32_t layers,
              VkImageLayout old_layout, VkImageLayout new_layout,
              VkPipelineStageFlags src_stage, VkAccessFlags src,
              VkPipelineStageFlags dst_stage, VkAccessFlags dst)
{
   const VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = src, .dstAccessMask = dst, .oldLayout = old_layout, .newLayout = new_layout,
      .image = image, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers } };
   vn_CmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
}

static void
transfer(struct vn_command_buffer *cmd, bool merge)
{
   const struct vn_blend_render *render = cmd_device(cmd)->blend;
   const struct transfer_area area = { .offset = cmd->blend.info.renderArea.offset,
      .extent = cmd->blend.info.renderArea.extent, .merge = merge };
   const VkCommandBuffer handle = vn_command_buffer_to_handle(cmd);
   cmd->bcn.internal = true;
   vn_CmdBindPipeline(handle, VK_PIPELINE_BIND_POINT_COMPUTE, cmd->blend.render_target->transfer);
   vn_CmdBindDescriptorSets(handle, VK_PIPELINE_BIND_POINT_COMPUTE, render->layout, 0, 1,
                            &cmd->blend.render_target->set, 0, NULL);
   vn_CmdPushConstants(handle, render->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(area), &area);
   vn_CmdDispatch(handle, DIV_ROUND_UP(area.extent.width, WORKGROUP),
                  DIV_ROUND_UP(area.extent.height, WORKGROUP), 1);
   cmd->bcn.internal = false;
   cmd->bcn.dirty = true;
}

bool
vn_blend_begin_draw(struct vn_command_buffer *cmd)
{
   struct vn_blend_command *blend = &cmd->blend;
   const struct vn_device *dev = cmd_device(cmd);
   const uint32_t family = cmd->base.vk.pool->queue_family_index;
   const VkQueueFlags queue = dev->physical_device->queue_family_properties[family].queueFamilyProperties.queueFlags;
   if (!blend->eligible || blend->active_queries || blend->conditional || blend->transform_feedback ||
       !(queue & VK_QUEUE_COMPUTE_BIT) || cmd->builder.is_simultaneous ||
       cmd->base.vk.level != VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
      vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_FEATURE_NOT_PRESENT);
      return false;
   }
   const struct vn_image_view *view = vn_image_view_from_handle(blend->target.imageView);
   const VkResult result = get_scratch(cmd, view->image);
   if (result != VK_SUCCESS) {
      vk_command_buffer_set_error(&cmd->base.vk, result);
      return false;
   }
   struct vn_blend_scratch *scratch = blend->render_target;

   blend->internal = true;
   const VkCommandBuffer handle = vn_command_buffer_to_handle(cmd);
   vn_CmdEndRendering(handle);
   image_barrier(handle, vn_image_to_handle((struct vn_image *)view->image), 1,
                 blend->target.imageLayout, VK_IMAGE_LAYOUT_GENERAL,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
   image_barrier(handle, scratch->image, CHANNELS,
                 scratch->initialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                 scratch->initialized ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                 scratch->initialized ? VK_ACCESS_SHADER_READ_BIT : 0,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
   scratch->initialized = true;
   transfer(cmd, false);
   image_barrier(handle, scratch->image, CHANNELS, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

   VkRenderingAttachmentInfo attachments[CHANNELS];
   for (unsigned c = 0; c < CHANNELS; ++c)
      attachments[c] = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
         .imageView = scratch->channels[c], .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
   VkRenderingInfo split = blend->info;
   split.colorAttachmentCount = CHANNELS;
   split.pColorAttachments = attachments;
   reload_depth_stencil(handle, blend);
   vn_CmdBeginRendering(handle, &split);
   return true;
}

void
vn_blend_end_draw(struct vn_command_buffer *cmd)
{
   struct vn_blend_command *blend = &cmd->blend;
   const VkCommandBuffer handle = vn_command_buffer_to_handle(cmd);
   const struct vn_image_view *view = vn_image_view_from_handle(blend->target.imageView);
   const VkImage logical = vn_image_to_handle((struct vn_image *)view->image);
   vn_CmdEndRendering(handle);
   image_barrier(handle, blend->render_target->image, CHANNELS, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
   image_barrier(handle, logical, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
   transfer(cmd, true);
   image_barrier(handle, logical, 1, VK_IMAGE_LAYOUT_GENERAL, blend->target.imageLayout,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                 VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
   blend->target.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
   reload_depth_stencil(handle, blend);
   vn_CmdBeginRendering(handle, &blend->info);
   blend->internal = false;
}
