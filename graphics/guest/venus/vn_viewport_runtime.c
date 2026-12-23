/* SPDX-License-Identifier: MIT */
#include "vn_viewport_runtime.h"

#include "vn_buffer.h"
#include "vn_command_buffer.h"
#include "vn_descriptor_set.h"
#include "vn_device.h"
#include "vn_device_memory.h"
#include "vn_physical_device.h"

enum { TABLES_PER_CHUNK = 64 };

struct vn_viewport_chunk {
   struct vn_viewport_chunk *next;
   VkBuffer buffer;
   VkDeviceMemory memory;
   VkDescriptorPool pool;
   VkDescriptorSet set;
   uint8_t *mapped;
   uint32_t stride, used;
};

VkResult
vn_viewport_device_init(struct vn_device *dev)
{
   if (!dev->viewport_remap)
      return VK_SUCCESS;

   const VkDescriptorSetLayoutBinding binding = {
      .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
      .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_GEOMETRY_BIT,
   };
   const VkDescriptorSetLayoutCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1, .pBindings = &binding,
   };
   return vn_CreateDescriptorSetLayout(vn_device_to_handle(dev), &info, &dev->base.vk.alloc,
                                       &dev->viewport_set_layout);
}

void
vn_viewport_device_fini(struct vn_device *dev)
{
   if (dev->viewport_set_layout)
      vn_DestroyDescriptorSetLayout(vn_device_to_handle(dev), dev->viewport_set_layout, &dev->base.vk.alloc);
}

static void
destroy_chunk(struct vn_command_buffer *cmd, struct vn_viewport_chunk *chunk)
{
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   const VkDevice device = vk_device_to_handle(cmd->base.vk.pool->base.device);
   if (chunk->pool)
      vn_DestroyDescriptorPool(device, chunk->pool, alloc);
   if (chunk->mapped) {
      const VkMemoryUnmapInfo info = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO, .memory = chunk->memory,
      };
      vn_UnmapMemory2(device, &info);
   }
   if (chunk->buffer)
      vn_DestroyBuffer(device, chunk->buffer, alloc);
   if (chunk->memory)
      vn_FreeMemory(device, chunk->memory, alloc);
   vk_free(alloc, chunk);
}

void
vn_viewport_command_reset(struct vn_command_buffer *cmd)
{
   while (cmd->viewport_chunks) {
      struct vn_viewport_chunk *chunk = cmd->viewport_chunks;
      cmd->viewport_chunks = chunk->next;
      destroy_chunk(cmd, chunk);
   }
   cmd->viewport_pipeline = NULL;
   cmd->viewport_overridden = 0;
   const struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   if (dev->viewport_remap)
      vk_dynamic_graphics_state_clear(&cmd->base.vk.dynamic_graphics_state);
}

static VkResult
alloc_chunk(struct vn_command_buffer *cmd, struct vn_viewport_chunk **out)
{
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   const VkDevice device = vn_device_to_handle(dev);
   const VkDeviceSize alignment = dev->physical_device->base.vk.properties.minUniformBufferOffsetAlignment;
   if (!alignment || alignment > UINT32_MAX / TABLES_PER_CHUNK)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   const VkDeviceSize stride = (sizeof(struct vn_viewport_table) + alignment - 1) & ~(alignment - 1);
   if (stride > UINT32_MAX / TABLES_PER_CHUNK)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   struct vn_viewport_chunk *chunk = vk_zalloc(alloc, sizeof(*chunk), VN_DEFAULT_ALIGN,
                                              VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
   if (!chunk)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   const VkBufferCreateInfo buffer = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = stride * TABLES_PER_CHUNK,
      .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
   };
   VkResult result = vn_CreateBuffer(device, &buffer, alloc, &chunk->buffer);
   if (result != VK_SUCCESS)
      goto fail;

   const struct vn_buffer *buf = vn_buffer_from_handle(chunk->buffer);
   const VkMemoryRequirements *req = &buf->requirements.memory.memoryRequirements;
   const VkPhysicalDeviceMemoryProperties *mem = &dev->physical_device->memory_properties;
   const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
   uint32_t type = 0;
   for (; type < mem->memoryTypeCount; ++type) {
      if ((req->memoryTypeBits & (1u << type)) && (mem->memoryTypes[type].propertyFlags & flags) == flags)
         break;
   }
   if (type == mem->memoryTypeCount) {
      result = VK_ERROR_FEATURE_NOT_PRESENT;
      goto fail;
   }

   const VkMemoryAllocateInfo memory = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req->size, .memoryTypeIndex = type,
   };
   result = vn_AllocateMemory(device, &memory, alloc, &chunk->memory);
   if (result != VK_SUCCESS)
      goto fail;
   const VkBindBufferMemoryInfo bind = {
      .sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO, .buffer = chunk->buffer, .memory = chunk->memory,
   };
   result = vn_BindBufferMemory2(device, 1, &bind);
   if (result != VK_SUCCESS)
      goto fail;
   const VkMemoryMapInfo map = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO, .memory = chunk->memory, .size = VK_WHOLE_SIZE,
   };
   void *mapped;
   result = vn_MapMemory2(device, &map, &mapped);
   if (result != VK_SUCCESS)
      goto fail;
   chunk->mapped = mapped;

   const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1 };
   const VkDescriptorPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size,
   };
   result = vn_CreateDescriptorPool(device, &pool, alloc, &chunk->pool);
   if (result != VK_SUCCESS)
      goto fail;
   const VkDescriptorSetAllocateInfo set = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = chunk->pool, .descriptorSetCount = 1, .pSetLayouts = &dev->viewport_set_layout,
   };
   result = vn_AllocateDescriptorSets(device, &set, &chunk->set);
   if (result != VK_SUCCESS)
      goto fail;

   const VkDescriptorBufferInfo data = { .buffer = chunk->buffer, .range = sizeof(struct vn_viewport_table) };
   const VkWriteDescriptorSet write = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = chunk->set, .descriptorType = pool_size.type, .descriptorCount = 1, .pBufferInfo = &data,
   };
   vn_UpdateDescriptorSets(device, 1, &write, 0, NULL);
   chunk->stride = stride;
   chunk->next = cmd->viewport_chunks;
   cmd->viewport_chunks = chunk;
   *out = chunk;
   return VK_SUCCESS;

fail:
   destroy_chunk(cmd, chunk);
   return result;
}

VkResult
vn_viewport_command_table(struct vn_command_buffer *cmd, const struct vn_viewport_pipeline *pipeline,
                          const VkViewport *host, VkDescriptorSet *set, uint32_t *offset)
{
   const struct vk_viewport_state *dynamic = &cmd->base.vk.dynamic_graphics_state.vp;
   const uint32_t viewport_count = pipeline->viewport_mode == VN_VIEWPORT_DYNAMIC_COUNT
      ? dynamic->viewport_count : pipeline->viewport_count;
   const uint32_t scissor_count = pipeline->scissor_mode == VN_VIEWPORT_DYNAMIC_COUNT
      ? dynamic->scissor_count : pipeline->scissor_count;
   const VkViewport *viewports = pipeline->viewport_mode == VN_VIEWPORT_STATIC
      ? pipeline->viewports : dynamic->viewports;
   const VkRect2D *scissors = pipeline->scissor_mode == VN_VIEWPORT_STATIC
      ? pipeline->scissors : dynamic->scissors;
   struct vn_viewport_table table;
   if (viewport_count != scissor_count || !vn_viewport_build_table(&table, host, viewport_count, viewports, scissors))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   /* A single host depth clamp represents all guest viewports only if
    * their clamp bounds match its fixed [0, 1] range.
    */
   if (pipeline->depth_clamp) {
      for (uint32_t i = 0; i < viewport_count; ++i) {
         if (viewports[i].minDepth != 0 || viewports[i].maxDepth != 1)
            return VK_ERROR_FEATURE_NOT_PRESENT;
      }
   }

   struct vn_viewport_chunk *chunk = cmd->viewport_chunks;
   if (!chunk || chunk->used == TABLES_PER_CHUNK) {
      const VkResult result = alloc_chunk(cmd, &chunk);
      if (result != VK_SUCCESS)
         return result;
   }
   *set = chunk->set;
   *offset = chunk->used++ * chunk->stride;
   memcpy(chunk->mapped + *offset, &table, sizeof(table));
   return VK_SUCCESS;
}
