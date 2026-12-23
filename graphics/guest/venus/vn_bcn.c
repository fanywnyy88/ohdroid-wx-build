/* SPDX-License-Identifier: MIT */
#include "vn_bcn.h"

#include "vn_command_buffer.h"
#include "vn_device.h"
#include "vn_entrypoints.h"
#include "vn_physical_device.h"

#include "vk_format.h"

#include "vn_bcn_shaders.h"

struct vn_bcn_mip {
   VkDeviceSize offset;
   uint32_t block_columns;
   uint32_t block_rows;
};

struct vn_bcn_image {
   VkBuffer buffer;
   VkDeviceMemory memory;
   VkFormat format;
   uint32_t array_layers;
   uint32_t block_bytes;
   struct vn_bcn_mip mips[];
};

struct vn_bcn_pipeline {
   VkDescriptorSetLayout set_layout;
   VkPipelineLayout layout;
   VkPipeline shader[4];
};

struct vn_bcn_scratch {
   struct vn_bcn_scratch *next;
   VkBuffer buffer;
   VkDeviceMemory memory;
   VkDescriptorPool pool;
};

struct vn_bcn_decode_args {
   int32_t format, width, height, layers, offset;
   int32_t row_length, image_height, x, y;
};

bool
vn_bcn_decodes(const struct vn_physical_device *physical_dev)
{
   return VN_DEBUG(BCN_DECODE) &&
          !physical_dev->renderer_texture_compression_bc;
}

bool
vn_bcn_emulates_format(const struct vn_physical_device *physical_dev,
                       VkFormat format)
{
   return (VN_DEBUG(BCN_TRANSFER) || VN_DEBUG(BCN_DECODE)) &&
          !physical_dev->renderer_texture_compression_bc &&
          format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK &&
          format <= VK_FORMAT_BC7_SRGB_BLOCK;
}

bool
vn_bcn_supports_image(VkImageType type,
                      VkImageTiling tiling,
                      VkImageCreateFlags flags,
                      VkImageUsageFlags usage)
{
   const VkImageUsageFlags supported = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
      VK_IMAGE_USAGE_TRANSFER_DST_BIT | (VN_DEBUG(BCN_DECODE) ? VK_IMAGE_USAGE_SAMPLED_BIT : 0);
   const VkImageCreateFlags supported_flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT |
      (VN_DEBUG(BCN_DECODE) ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0);
   return type == VK_IMAGE_TYPE_2D && tiling == VK_IMAGE_TILING_OPTIMAL &&
          !(flags & ~supported_flags) && !(usage & ~supported);
}

VkFormat
vn_bcn_host_format(VkFormat format)
{
   if (!VN_DEBUG(BCN_DECODE))
      return VK_FORMAT_R8G8B8A8_UNORM;

   switch (format) {
   case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
   case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
   case VK_FORMAT_BC2_SRGB_BLOCK:
   case VK_FORMAT_BC3_SRGB_BLOCK:
   case VK_FORMAT_BC7_SRGB_BLOCK:
      return VK_FORMAT_R8G8B8A8_SRGB;
   case VK_FORMAT_BC4_SNORM_BLOCK:
   case VK_FORMAT_BC5_SNORM_BLOCK:
      return VK_FORMAT_R8G8B8A8_SNORM;
   case VK_FORMAT_BC6H_UFLOAT_BLOCK:
   case VK_FORMAT_BC6H_SFLOAT_BLOCK:
      return VK_FORMAT_R16G16B16A16_SFLOAT;
   default:
      return VK_FORMAT_R8G8B8A8_UNORM;
   }
}

bool
vn_bcn_translate_format_list(VkFormat format,
                             const void *pnext,
                             struct vn_bcn_format_list *host)
{
   if (!pnext)
      return true;

   const VkImageFormatListCreateInfo *guest = pnext;
   if (!VN_DEBUG(BCN_DECODE) ||
       guest->sType != VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO ||
       guest->pNext)
      return false;

   const VkFormat linear = vk_format_srgb_to_linear(format);
   host->info = (VkImageFormatListCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .pViewFormats = host->formats,
   };
   for (uint32_t i = 0; i < guest->viewFormatCount; i++) {
      const VkFormat view = guest->pViewFormats[i];
      if (vk_format_srgb_to_linear(view) != linear)
         return false;
      const VkFormat translated = vn_bcn_host_format(view);
      bool present = false;
      for (uint32_t j = 0; j < host->info.viewFormatCount; j++)
         present |= host->formats[j] == translated;
      if (present)
         continue;
      if (host->info.viewFormatCount == ARRAY_SIZE(host->formats))
         return false;
      host->formats[host->info.viewFormatCount++] = translated;
   }
   return true;
}

static uint32_t
vn_bcn_block_count(uint32_t texels)
{
   return DIV_ROUND_UP(texels, 4);
}

static uint32_t
vn_bcn_block_bytes(VkFormat format)
{
   return format <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK ||
                format == VK_FORMAT_BC4_UNORM_BLOCK ||
                format == VK_FORMAT_BC4_SNORM_BLOCK ? 8 : 16;
}

static VkResult
vn_bcn_buffer_create(struct vn_device *dev,
                     const VkBufferCreateInfo *info,
                     const VkAllocationCallbacks *alloc,
                     VkBuffer *buffer,
                     VkDeviceMemory *memory)
{
   const VkDevice device = vn_device_to_handle(dev);
   VkResult result = vn_CreateBuffer(device, info, alloc, buffer);
   if (result != VK_SUCCESS)
      return result;

   const VkBufferMemoryRequirementsInfo2 query = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2,
      .buffer = *buffer,
   };
   VkMemoryDedicatedRequirements dedicated = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS,
   };
   VkMemoryRequirements2 props = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
      .pNext = &dedicated,
   };
   vn_GetBufferMemoryRequirements2(device, &query, &props);
   uint32_t allowed = props.memoryRequirements.memoryTypeBits;
   uint32_t preferred = 0;
   const VkPhysicalDeviceMemoryProperties *memory_types = &dev->physical_device->memory_properties;
   for (uint32_t i = 0; i < memory_types->memoryTypeCount; i++) {
      if (memory_types->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
         preferred |= 1u << i;
   }
   if (allowed & preferred)
      allowed &= preferred;
   if (!allowed)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   const VkMemoryDedicatedAllocateInfo dedicated_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      .buffer = *buffer,
   };
   const VkMemoryAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .pNext = dedicated.requiresDedicatedAllocation ? &dedicated_info : NULL,
      .allocationSize = props.memoryRequirements.size,
      .memoryTypeIndex = ffs(allowed) - 1,
   };
   result = vn_AllocateMemory(device, &alloc_info, alloc, memory);
   if (result != VK_SUCCESS)
      return result;

   const VkBindBufferMemoryInfo binding = {
      .sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO,
      .buffer = *buffer,
      .memory = *memory,
   };
   return vn_BindBufferMemory2(device, 1, &binding);
}

VkResult
vn_bcn_image_create(struct vn_device *dev,
                    const VkImageCreateInfo *info,
                    const VkAllocationCallbacks *alloc,
                    struct vn_bcn_image **out)
{
   const size_t object_size = sizeof(struct vn_bcn_image) +
                              info->mipLevels * sizeof(struct vn_bcn_mip);
   struct vn_bcn_image *image = vk_zalloc(alloc, object_size, 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!image)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   image->format = info->format;
   image->array_layers = info->arrayLayers;
   image->block_bytes = vn_bcn_block_bytes(info->format);
   VkDeviceSize size = 0;
   for (uint32_t i = 0; i < info->mipLevels; i++) {
      struct vn_bcn_mip *mip = &image->mips[i];
      mip->offset = size;
      mip->block_columns = vn_bcn_block_count(u_minify(info->extent.width, i));
      mip->block_rows = vn_bcn_block_count(u_minify(info->extent.height, i));
      size += (VkDeviceSize)mip->block_columns * mip->block_rows *
              image->array_layers * image->block_bytes;
   }

   const VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               (dev->bcn ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0),
      .sharingMode = info->sharingMode,
      .queueFamilyIndexCount = info->queueFamilyIndexCount,
      .pQueueFamilyIndices = info->pQueueFamilyIndices,
   };
   const VkResult result = vn_bcn_buffer_create(dev, &buffer_info, alloc, &image->buffer, &image->memory);
   if (result != VK_SUCCESS) {
      vn_bcn_image_destroy(dev, alloc, image);
      return result;
   }
   *out = image;
   return VK_SUCCESS;
}

void
vn_bcn_image_destroy(struct vn_device *dev,
                     const VkAllocationCallbacks *alloc,
                     struct vn_bcn_image *image)
{
   if (!image)
      return;
   const VkDevice device = vn_device_to_handle(dev);
   vn_DestroyBuffer(device, image->buffer, alloc);
   vn_FreeMemory(device, image->memory, alloc);
   vk_free(alloc, image);
}

static uint32_t
vn_bcn_layer_count(const struct vn_bcn_image *image, VkImageSubresourceLayers layers)
{
   return layers.layerCount == VK_REMAINING_ARRAY_LAYERS ?
          image->array_layers - layers.baseArrayLayer : layers.layerCount;
}

static VkDeviceSize
vn_bcn_block_offset(const struct vn_bcn_image *image,
                     VkImageSubresourceLayers layers,
                     VkOffset3D offset, uint32_t layer, uint32_t row)
{
   const struct vn_bcn_mip *mip = &image->mips[layers.mipLevel];
   const VkDeviceSize block_y = ((VkDeviceSize)layers.baseArrayLayer + layer) *
                               mip->block_rows + offset.y / 4 + row;
   return mip->offset + (block_y * mip->block_columns + offset.x / 4) * image->block_bytes;
}

static void
vn_bcn_barrier(VkCommandBuffer cmd, VkBuffer buffer, VkAccessFlags access)
{
   const VkBufferMemoryBarrier dep = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = access,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .buffer = buffer,
      .size = VK_WHOLE_SIZE,
   };
   vn_CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, 0, NULL, 1, &dep, 0, NULL);
}

struct vn_bcn_copy {
   VkCommandBuffer cmd;
   VkBuffer src;
   VkBuffer dst;
   uint32_t count;
   VkBufferCopy spans[32];
};

static void
vn_bcn_flush_copy(struct vn_bcn_copy *copy)
{
   if (copy->count) {
      vn_CmdCopyBuffer(copy->cmd, copy->src, copy->dst, copy->count, copy->spans);
      copy->count = 0;
   }
}

static void
vn_bcn_push_copy(struct vn_bcn_copy *copy, VkDeviceSize src, VkDeviceSize dst, VkDeviceSize size)
{
   if (copy->count) {
      VkBufferCopy *last = &copy->spans[copy->count - 1];
      if (last->srcOffset + last->size == src && last->dstOffset + last->size == dst) {
         last->size += size;
         return;
      }
   }
   if (copy->count == ARRAY_SIZE(copy->spans))
      vn_bcn_flush_copy(copy);
   copy->spans[copy->count++] = (VkBufferCopy){src, dst, size};
}

void
vn_bcn_copy_buffer_image(VkCommandBuffer cmd, VkBuffer buffer,
                         const struct vn_bcn_image *image,
                         const VkBufferImageCopy *region, bool upload)
{
   const uint32_t layers = vn_bcn_layer_count(image, region->imageSubresource);
   const uint32_t rows = vn_bcn_block_count(region->imageExtent.height);
   const uint32_t row_length = region->bufferRowLength ?
                               region->bufferRowLength : region->imageExtent.width;
   const uint32_t image_height = region->bufferImageHeight ?
                                 region->bufferImageHeight : region->imageExtent.height;
   const VkDeviceSize pitch = (VkDeviceSize)vn_bcn_block_count(row_length) * image->block_bytes;
   const VkDeviceSize slice = pitch * vn_bcn_block_count(image_height);
   const VkDeviceSize width = (VkDeviceSize)vn_bcn_block_count(region->imageExtent.width) * image->block_bytes;
   struct vn_bcn_copy copy = {
      .cmd = cmd,
      .src = upload ? buffer : image->buffer,
      .dst = upload ? image->buffer : buffer,
   };
   vn_bcn_barrier(cmd, image->buffer, upload ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT);
   for (uint32_t layer = 0; layer < layers; layer++) {
      for (uint32_t row = 0; row < rows; row++) {
         const VkDeviceSize packed = region->bufferOffset + slice * layer + pitch * row;
         const VkDeviceSize stored = vn_bcn_block_offset(image, region->imageSubresource, region->imageOffset, layer, row);
         vn_bcn_push_copy(&copy, upload ? packed : stored, upload ? stored : packed, width);
      }
   }
   vn_bcn_flush_copy(&copy);
}

void
vn_bcn_copy_image(VkCommandBuffer cmd, const struct vn_bcn_image *src,
                  const struct vn_bcn_image *dst, const VkImageCopy *region)
{
   assert(src->block_bytes == dst->block_bytes);
   const uint32_t layers = vn_bcn_layer_count(src, region->srcSubresource);
   const uint32_t rows = vn_bcn_block_count(region->extent.height);
   const VkDeviceSize width = (VkDeviceSize)vn_bcn_block_count(region->extent.width) * src->block_bytes;
   struct vn_bcn_copy copy = { .cmd = cmd, .src = src->buffer, .dst = dst->buffer };
   vn_bcn_barrier(cmd, src->buffer, VK_ACCESS_TRANSFER_READ_BIT);
   vn_bcn_barrier(cmd, dst->buffer, VK_ACCESS_TRANSFER_WRITE_BIT);
   for (uint32_t layer = 0; layer < layers; layer++) {
      for (uint32_t row = 0; row < rows; row++) {
         const VkDeviceSize from = vn_bcn_block_offset(src, region->srcSubresource, region->srcOffset, layer, row);
         const VkDeviceSize to = vn_bcn_block_offset(dst, region->dstSubresource, region->dstOffset, layer, row);
         vn_bcn_push_copy(&copy, from, to, width);
      }
   }
   vn_bcn_flush_copy(&copy);
}

VkResult
vn_bcn_pipeline_init(struct vn_device *dev)
{
   if (!vn_bcn_decodes(dev->physical_device))
      return VK_SUCCESS;

   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   struct vn_bcn_pipeline *pipeline = vk_zalloc(alloc, sizeof(*pipeline), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!pipeline)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   dev->bcn = pipeline;

   const VkDescriptorSetLayoutBinding bindings[] = {
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
   };
   const VkDescriptorSetLayoutCreateInfo set_info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = ARRAY_SIZE(bindings), .pBindings = bindings,
   };
   VkResult result = vn_CreateDescriptorSetLayout(device, &set_info, alloc, &pipeline->set_layout);
   if (result != VK_SUCCESS)
      return result;

   const VkPushConstantRange constants = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct vn_bcn_decode_args) };
   const VkPipelineLayoutCreateInfo layout_info = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &pipeline->set_layout,
      .pushConstantRangeCount = 1, .pPushConstantRanges = &constants,
   };
   result = vn_CreatePipelineLayout(device, &layout_info, alloc, &pipeline->layout);
   if (result != VK_SUCCESS)
      return result;

   const VkShaderModuleCreateInfo modules[] = {
      { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(vn_bcn_s3tc_spv), vn_bcn_s3tc_spv },
      { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(vn_bcn_rgtc_spv), vn_bcn_rgtc_spv },
      { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(vn_bcn_bc6_spv), vn_bcn_bc6_spv },
      { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(vn_bcn_bc7_spv), vn_bcn_bc7_spv },
   };
   for (uint32_t i = 0; i < ARRAY_SIZE(modules); i++) {
      VkShaderModule module;
      result = vn_CreateShaderModule(device, &modules[i], alloc, &module);
      if (result != VK_SUCCESS)
         return result;
      const VkComputePipelineCreateInfo create = {
         .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
         .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" },
         .layout = pipeline->layout,
      };
      result = vn_CreateComputePipelines(device, VK_NULL_HANDLE, 1, &create, alloc, &pipeline->shader[i]);
      vn_DestroyShaderModule(device, module, alloc);
      if (result != VK_SUCCESS)
         return result;
   }
   return VK_SUCCESS;
}

void
vn_bcn_pipeline_fini(struct vn_device *dev)
{
   struct vn_bcn_pipeline *pipeline = dev->bcn;
   if (!pipeline)
      return;
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   for (uint32_t i = 0; i < ARRAY_SIZE(pipeline->shader); i++)
      vn_DestroyPipeline(device, pipeline->shader[i], alloc);
   vn_DestroyPipelineLayout(device, pipeline->layout, alloc);
   vn_DestroyDescriptorSetLayout(device, pipeline->set_layout, alloc);
   vk_free(alloc, pipeline);
   dev->bcn = NULL;
}

void
vn_bcn_cmd_reset(struct vn_command_buffer *cmd)
{
   if (cmd->bcn.scratch) {
      struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
      const VkDevice device = vn_device_to_handle(dev);
      const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
      while (cmd->bcn.scratch) {
         struct vn_bcn_scratch *entry = cmd->bcn.scratch;
         cmd->bcn.scratch = entry->next;
         vn_DestroyDescriptorPool(device, entry->pool, alloc);
         vn_DestroyBuffer(device, entry->buffer, alloc);
         vn_FreeMemory(device, entry->memory, alloc);
         vk_free(alloc, entry);
      }
   }
   vk_free(&cmd->base.vk.pool->alloc, cmd->bcn.state);
   memset(&cmd->bcn, 0, sizeof(cmd->bcn));
}

void
vn_bcn_save_state(struct vn_command_buffer *cmd, const void *packet, size_t size)
{
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   if ((!dev->bcn && !dev->blend && !dev->xfb && !dev->vertex_replay && !dev->compute_statistics) ||
       cmd->bcn.internal)
      return;
   if (size > SIZE_MAX - cmd->bcn.state_size) {
      vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_OUT_OF_HOST_MEMORY);
      return;
   }
   const size_t required = cmd->bcn.state_size + size;
   if (required > cmd->bcn.state_capacity) {
      const size_t capacity = MAX2(required, cmd->bcn.state_capacity <= SIZE_MAX / 2 ?
                                   cmd->bcn.state_capacity * 2 : required);
      void *state = vk_realloc(&cmd->base.vk.pool->alloc, cmd->bcn.state, capacity, 8,
                               VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (!state) {
         vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_OUT_OF_HOST_MEMORY);
         return;
      }
      cmd->bcn.state = state;
      cmd->bcn.state_capacity = capacity;
   }
   memcpy((char *)cmd->bcn.state + cmd->bcn.state_size, packet, size);
   cmd->bcn.state_size = required;
}

void
vn_bcn_restore_state(struct vn_command_buffer *cmd)
{
   if (!cmd->bcn.dirty || cmd->bcn.internal)
      return;
   const size_t size = cmd->bcn.state_size;
   if (size) {
      if (!vn_cs_encoder_reserve(&cmd->cs, size)) {
         vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_OUT_OF_HOST_MEMORY);
         return;
      }
      vn_cs_encoder_write(&cmd->cs, size, cmd->bcn.state, size);
   }
   cmd->bcn.dirty = false;
}

static VkResult
vn_bcn_decode_scratch(struct vn_command_buffer *cmd, struct vn_device *dev,
                      VkDeviceSize size, struct vn_bcn_scratch **out, VkDescriptorSet *set)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_bcn_scratch *scratch = vk_zalloc(alloc, sizeof(*scratch), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!scratch)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   scratch->next = cmd->bcn.scratch;
   cmd->bcn.scratch = scratch;

   const VkBufferCreateInfo buffer = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
   };
   VkResult result = vn_bcn_buffer_create(dev, &buffer, alloc, &scratch->buffer, &scratch->memory);
   if (result != VK_SUCCESS)
      return result;

   const VkDescriptorPoolSize descriptors = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
   const VkDescriptorPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &descriptors,
   };
   result = vn_CreateDescriptorPool(device, &pool, alloc, &scratch->pool);
   if (result != VK_SUCCESS)
      return result;

   const VkDescriptorSetAllocateInfo alloc_set = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = scratch->pool,
      .descriptorSetCount = 1, .pSetLayouts = &dev->bcn->set_layout,
   };
   result = vn_AllocateDescriptorSets(device, &alloc_set, set);
   if (result == VK_SUCCESS)
      *out = scratch;
   return result;
}

static void
vn_bcn_buffer_barrier(VkCommandBuffer cmd, VkBuffer buffer,
                      VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                      VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
   const VkBufferMemoryBarrier dep = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
      .srcAccessMask = src_access, .dstAccessMask = dst_access,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .buffer = buffer, .size = VK_WHOLE_SIZE,
   };
   vn_CmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 1, &dep, 0, NULL);
}

void
vn_bcn_decode(VkCommandBuffer handle, VkImage image,
              const struct vn_bcn_image *blocks, VkImageLayout layout,
              VkImageSubresourceLayers layers, VkOffset3D offset, VkExtent3D extent)
{
   struct vn_command_buffer *cmd = vn_command_buffer_from_handle(handle);
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const struct vn_bcn_pipeline *pipeline = dev->bcn;
   if (!pipeline)
      return;

   const uint32_t family = cmd->base.vk.pool->queue_family_index;
   const VkQueueFlags queue_flags = dev->physical_device->queue_family_properties[family].queueFamilyProperties.queueFlags;
   if (!(queue_flags & VK_QUEUE_COMPUTE_BIT) || cmd->builder.is_simultaneous) {
      vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_FEATURE_NOT_PRESENT);
      return;
   }

   const struct vn_bcn_mip *mip = &blocks->mips[layers.mipLevel];
   layers.layerCount = vn_bcn_layer_count(blocks, layers);
   const uint32_t decoder = blocks->format <= VK_FORMAT_BC3_SRGB_BLOCK ? 0 :
      blocks->format <= VK_FORMAT_BC5_SNORM_BLOCK ? 1 :
      blocks->format <= VK_FORMAT_BC6H_SFLOAT_BLOCK ? 2 : 3;
   const VkDeviceSize size = (VkDeviceSize)extent.width * extent.height * layers.layerCount * (decoder == 2 ? 8 : 4);
   const VkDeviceSize start = vn_bcn_block_offset(blocks, layers, offset, 0, 0);
   const VkDeviceSize end = vn_bcn_block_offset(blocks, layers, offset, layers.layerCount - 1,
                                               vn_bcn_block_count(extent.height) - 1) +
                           (VkDeviceSize)vn_bcn_block_count(extent.width) * blocks->block_bytes;
   const struct vk_properties *limits = &dev->physical_device->base.vk.properties;
   const VkDeviceSize alignment = limits->minStorageBufferOffsetAlignment;
   const VkDeviceSize aligned = start - start % alignment;
   if (size > limits->maxStorageBufferRange || end - aligned > limits->maxStorageBufferRange) {
      vk_command_buffer_set_error(&cmd->base.vk, VK_ERROR_FEATURE_NOT_PRESENT);
      return;
   }

   struct vn_bcn_scratch *scratch;
   VkDescriptorSet set;
   const VkResult result = vn_bcn_decode_scratch(cmd, dev, size, &scratch, &set);
   if (result != VK_SUCCESS) {
      vk_command_buffer_set_error(&cmd->base.vk, result);
      return;
   }
   const VkDescriptorBufferInfo buffers[] = {
      { scratch->buffer, 0, size }, { blocks->buffer, aligned, end - aligned },
   };
   const VkWriteDescriptorSet writes[] = {
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[0] },
      { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[1] },
   };
   vn_UpdateDescriptorSets(vn_device_to_handle(dev), ARRAY_SIZE(writes), writes, 0, NULL);

   const struct vn_bcn_decode_args args = {
      .format = blocks->format, .width = extent.width, .height = extent.height, .layers = layers.layerCount,
      .offset = (start - aligned) / sizeof(uint32_t),
      .row_length = mip->block_columns * 4, .image_height = mip->block_rows * 4,
   };
   vn_bcn_buffer_barrier(handle, blocks->buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
   cmd->bcn.internal = true;
   vn_CmdBindPipeline(handle, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->shader[decoder]);
   vn_CmdBindDescriptorSets(handle, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 1, &set, 0, NULL);
   vn_CmdPushConstants(handle, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args), &args);
   vn_CmdDispatch(handle, DIV_ROUND_UP(extent.width, 8), DIV_ROUND_UP(extent.height, 8), layers.layerCount);
   vn_bcn_buffer_barrier(handle, scratch->buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   const VkBufferImageCopy copy = { .imageSubresource = layers, .imageOffset = offset, .imageExtent = extent };
   vn_CmdCopyBufferToImage(handle, scratch->buffer, image, layout, 1, &copy);
   cmd->bcn.internal = false;
   cmd->bcn.dirty = true;
}
