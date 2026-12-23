/* SPDX-License-Identifier: MIT */
#include "vn_load_none.h"

#include "vn_command_buffer.h"
#include "vn_device.h"
#include "vn_image.h"
#include "vn_physical_device.h"
#include "vk_format.h"

struct vn_load_none_attachment {
   struct vn_load_none_attachment *next;
   VkImage image;
   VkDeviceMemory memory;
   VkImageView view;
   VkFormat format;
   VkImageAspectFlags aspects;
   VkExtent2D extent;
   uint32_t slot;
};

static struct vn_device *
load_none_device(struct vn_command_buffer *cmd)
{
   return vn_device_from_vk(cmd->base.vk.pool->base.device);
}

static void
destroy_attachment(VkDevice device, const VkAllocationCallbacks *alloc,
                   struct vn_load_none_attachment *attachment)
{
   vn_DestroyImageView(device, attachment->view, alloc);
   vn_DestroyImage(device, attachment->image, alloc);
   vn_FreeMemory(device, attachment->memory, alloc);
   vk_free(alloc, attachment);
}

void
vn_load_none_reset(struct vn_command_buffer *cmd)
{
   if (!cmd->load_none)
      return;

   const VkDevice device = vn_device_to_handle(load_none_device(cmd));
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   while (cmd->load_none) {
      struct vn_load_none_attachment *attachment = cmd->load_none;
      cmd->load_none = attachment->next;
      destroy_attachment(device, alloc, attachment);
   }
}

static VkResult
init_attachment(struct vn_device *dev, const VkAllocationCallbacks *alloc,
                struct vn_load_none_attachment *attachment)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkImageCreateInfo image = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = attachment->format,
      .extent = { attachment->extent.width, attachment->extent.height, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = attachment->aspects == VK_IMAGE_ASPECT_COLOR_BIT ?
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
   };
   VkResult result = vn_CreateImage(device, &image, alloc, &attachment->image);
   if (result != VK_SUCCESS)
      return result;

   const VkImageMemoryRequirementsInfo2 query = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
      .image = attachment->image,
   };
   VkMemoryDedicatedRequirements dedicated = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS,
   };
   VkMemoryRequirements2 requirements = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &dedicated,
   };
   vn_GetImageMemoryRequirements2(device, &query, &requirements);
   const VkPhysicalDeviceMemoryProperties *properties = &dev->physical_device->memory_properties;
   const uint32_t allowed = requirements.memoryRequirements.memoryTypeBits;
   if (!allowed)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   uint32_t local = 0;
   for (uint32_t i = 0; i < properties->memoryTypeCount; i++) {
      if (properties->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
         local |= 1u << i;
   }
   const uint32_t memory_types = allowed & local ? allowed & local : allowed;
   const VkMemoryDedicatedAllocateInfo dedicated_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .image = attachment->image,
   };
   const VkMemoryAllocateInfo memory = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = dedicated.requiresDedicatedAllocation ? &dedicated_info : NULL,
      .allocationSize = requirements.memoryRequirements.size,
      .memoryTypeIndex = ffs(memory_types) - 1,
   };
   result = vn_AllocateMemory(device, &memory, alloc, &attachment->memory);
   if (result != VK_SUCCESS)
      return result;

   const VkBindImageMemoryInfo bind = {
      .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
      .image = attachment->image, .memory = attachment->memory,
   };
   result = vn_BindImageMemory2(device, 1, &bind);
   if (result != VK_SUCCESS)
      return result;

   const VkImageViewCreateInfo view = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = attachment->image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = attachment->format,
      .subresourceRange = { attachment->aspects, 0, 1, 0, 1 },
   };
   return vn_CreateImageView(device, &view, alloc, &attachment->view);
}

static VkResult
get_attachment(struct vn_command_buffer *cmd, uint32_t slot, VkFormat format,
               VkExtent2D extent, struct vn_load_none_attachment **out)
{
   for (struct vn_load_none_attachment *entry = cmd->load_none; entry; entry = entry->next) {
      if (entry->slot == slot && entry->format == format &&
          entry->extent.width >= extent.width && entry->extent.height >= extent.height) {
         *out = entry;
         return VK_SUCCESS;
      }
   }

   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_load_none_attachment *attachment =
      vk_zalloc(alloc, sizeof(*attachment), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!attachment)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   attachment->format = format;
   attachment->aspects = vk_format_aspects(format);
   attachment->extent = extent;
   attachment->slot = slot;
   struct vn_device *dev = load_none_device(cmd);
   const VkResult result = init_attachment(dev, alloc, attachment);
   if (result != VK_SUCCESS) {
      destroy_attachment(vn_device_to_handle(dev), alloc, attachment);
      return result;
   }
   attachment->next = cmd->load_none;
   cmd->load_none = attachment;
   *out = attachment;
   return VK_SUCCESS;
}

static bool
load_none(const VkRenderingAttachmentInfo *attachment)
{
   return attachment && attachment->loadOp == VK_ATTACHMENT_LOAD_OP_NONE;
}

static bool
can_isolate(const VkRenderingAttachmentInfo *attachment, VkImageAspectFlags aspect)
{
   const struct vn_image_view *view = vn_image_view_from_handle(attachment->imageView);
   if (attachment->pNext || attachment->storeOp != VK_ATTACHMENT_STORE_OP_NONE ||
       attachment->resolveMode != VK_RESOLVE_MODE_NONE || !view->load_none_format ||
       !(view->load_none_aspects & aspect) || view->image->base.vk.samples != VK_SAMPLE_COUNT_1_BIT)
      return false;

   switch (attachment->imageLayout) {
   case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL:
      return true;
   case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
      return aspect == VK_IMAGE_ASPECT_COLOR_BIT;
   case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
   case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
   case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL:
      return aspect != VK_IMAGE_ASPECT_COLOR_BIT;
   default:
      return false;
   }
}

static VkResult
isolate_attachment(struct vn_command_buffer *cmd, const VkRenderingInfo *info,
                   VkRenderingAttachmentInfo *attachment, uint32_t slot, VkImageMemoryBarrier *barrier)
{
   if (info->pNext || info->viewMask || info->layerCount != 1 ||
       (info->flags & ~VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT) ||
       cmd->builder.is_simultaneous || (cmd->base.vk.pool->flags & VK_COMMAND_POOL_CREATE_PROTECTED_BIT))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const struct vn_image_view *view = vn_image_view_from_handle(attachment->imageView);
   const VkRect2D area = info->renderArea;
   const VkExtent2D extent = {
      (uint32_t)area.offset.x + area.extent.width,
      (uint32_t)area.offset.y + area.extent.height,
   };
   struct vn_load_none_attachment *private;
   const VkResult result = get_attachment(cmd, slot, view->load_none_format, extent, &private);
   if (result != VK_SUCCESS)
      return result;

   const bool color = private->aspects == VK_IMAGE_ASPECT_COLOR_BIT;
   const VkAccessFlags write = color ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT :
                                      VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
   const VkAccessFlags read = color ? VK_ACCESS_COLOR_ATTACHMENT_READ_BIT :
                                     VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
   attachment->imageView = private->view;
   attachment->imageLayout = color ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL :
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
   *barrier = (VkImageMemoryBarrier) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = write,
      .dstAccessMask = read | write,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = attachment->imageLayout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = private->image,
      .subresourceRange = { private->aspects, 0, 1, 0, 1 },
   };
   return VK_SUCCESS;
}

static VkResult
isolate_depth_stencil(struct vn_command_buffer *cmd, const VkRenderingInfo *info,
                      struct vn_load_none_rendering *out, VkImageMemoryBarrier *barrier, bool *isolated)
{
   const bool depth_none = load_none(info->pDepthAttachment);
   const bool stencil_none = load_none(info->pStencilAttachment);
   if (!depth_none && !stencil_none)
      return VK_SUCCESS;

   if (depth_none) {
      out->depth = *info->pDepthAttachment;
      out->depth.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      out->info.pDepthAttachment = &out->depth;
   }
   if (stencil_none) {
      out->stencil = *info->pStencilAttachment;
      out->stencil.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      out->info.pStencilAttachment = &out->stencil;
   }

   const bool depth_bound = info->pDepthAttachment && info->pDepthAttachment->imageView;
   const bool stencil_bound = info->pStencilAttachment && info->pStencilAttachment->imageView;
   if (!(depth_none && depth_bound) && !(stencil_none && stencil_bound))
      return VK_SUCCESS;

   /* Vulkan requires the same view for depth and stencil when both are bound. */
   if ((depth_bound && (!depth_none || !can_isolate(&out->depth, VK_IMAGE_ASPECT_DEPTH_BIT))) ||
       (stencil_bound && (!stencil_none || !can_isolate(&out->stencil, VK_IMAGE_ASPECT_STENCIL_BIT))) ||
       (depth_bound && stencil_bound && out->depth.imageView != out->stencil.imageView))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   VkRenderingAttachmentInfo *selected = depth_bound ? &out->depth : &out->stencil;
   const VkResult result = isolate_attachment(cmd, info, selected, MESA_VK_MAX_COLOR_ATTACHMENTS, barrier);
   if (result != VK_SUCCESS)
      return result;
   if (depth_bound && stencil_bound) {
      out->stencil.imageView = out->depth.imageView;
      out->stencil.imageLayout = out->depth.imageLayout;
   }
   *isolated = true;
   return VK_SUCCESS;
}

VkResult
vn_load_none_prepare(struct vn_command_buffer *cmd, const VkRenderingInfo *info,
                     struct vn_load_none_rendering *rendering)
{
   rendering->info = *info;
   struct vn_device *dev = load_none_device(cmd);
   const struct vn_physical_device *physical = dev->physical_device;
   if (physical->renderer_version >= VK_API_VERSION_1_4 ||
       physical->renderer_extensions.KHR_load_store_op_none ||
       physical->renderer_extensions.EXT_load_store_op_none)
      return VK_SUCCESS;

   VkImageMemoryBarrier barriers[MESA_VK_MAX_COLOR_ATTACHMENTS + 1];
   uint32_t color_count = 0;
   for (uint32_t i = 0; i < info->colorAttachmentCount; i++) {
      const VkRenderingAttachmentInfo *color = &info->pColorAttachments[i];
      if (!load_none(color))
         continue;
      if (info->colorAttachmentCount > MESA_VK_MAX_COLOR_ATTACHMENTS)
         return VK_ERROR_FEATURE_NOT_PRESENT;
      if (rendering->info.pColorAttachments == info->pColorAttachments) {
         memcpy(rendering->colors, info->pColorAttachments, info->colorAttachmentCount * sizeof(*color));
         rendering->info.pColorAttachments = rendering->colors;
      }
      VkRenderingAttachmentInfo *replacement = &rendering->colors[i];
      replacement->loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      if (!color->imageView)
         continue;

      /* The trial assumes that the guest leaves the isolated slots inactive. */
      if (!can_isolate(color, VK_IMAGE_ASPECT_COLOR_BIT))
         return VK_ERROR_FEATURE_NOT_PRESENT;
      const VkResult result = isolate_attachment(cmd, info, replacement, i, &barriers[color_count]);
      if (result != VK_SUCCESS)
         return result;
      color_count++;
   }

   bool depth_stencil = false;
   const VkResult result = isolate_depth_stencil(cmd, info, rendering, &barriers[color_count], &depth_stencil);
   if (result != VK_SUCCESS)
      return result;
   if (color_count || depth_stencil) {
      VkPipelineStageFlags stages = 0;
      if (color_count)
         stages |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      if (depth_stencil)
         stages |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
      const VkCommandBuffer handle = vn_command_buffer_to_handle(cmd);
      vn_CmdPipelineBarrier(handle, stages, stages, 0,
                            0, NULL, 0, NULL, color_count + depth_stencil, barriers);
      if (VN_DEBUG(RESULT)) {
         if (color_count)
            vn_log(dev->instance, "load_none isolated %u color attachments", color_count);
         if (depth_stencil)
            vn_log(dev->instance, "load_none isolated depth/stencil attachment");
      }
   }
   return VK_SUCCESS;
}
