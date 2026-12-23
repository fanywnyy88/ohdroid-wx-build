/* SPDX-License-Identifier: MIT */
#include "vn_compute_statistics_runtime.h"

#include "vn_buffer.h"
#include "vn_command_buffer.h"
#include "vn_device.h"
#include "vn_physical_device.h"
#include "vn_query_pool.h"

static const uint32_t accumulate_code[] =
#include "vn_compute_statistics.spv.h"
;

static const uint32_t restart_code[] =
#include "vn_statistics_restart.spv.h"
;

static const uint32_t draw_mask_code[] =
#include "vn_indirect_draw_mask.spv.h"
;

static const uint32_t clipping_code[] =
#include "vn_clipping_statistics.spv.h"
;

void
vn_compute_statistics_fini(struct vn_device *dev)
{
   struct vn_compute_statistics *state = dev->compute_statistics;
   if (!state)
      return;

   VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   vn_DestroyPipeline(device, state->clipping_pipeline, alloc);
   vn_DestroyPipeline(device, state->draw_mask_pipeline, alloc);
   vn_DestroyPipeline(device, state->restart_pipeline, alloc);
   vn_DestroyPipeline(device, state->pipeline, alloc);
   vn_DestroyPipelineLayout(device, state->layout, alloc);
   vn_DestroyDescriptorSetLayout(device, state->set_layout, alloc);
   vn_DestroyDescriptorSetLayout(device, state->fragment_layout, alloc);
   vk_free(alloc, state);
   dev->compute_statistics = NULL;
}

static VkResult
vn_statistics_create_pipeline(struct vn_device *dev, const uint32_t *code, size_t size, VkPipeline *out)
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
   const VkComputePipelineCreateInfo pipeline = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" },
      .layout = dev->compute_statistics->layout,
   };
   result = vn_CreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, alloc, out);
   vn_DestroyShaderModule(device, shader, alloc);
   return result;
}

VkResult
vn_compute_statistics_init(struct vn_device *dev)
{
#ifdef VN_TESS_EXECUTION_BUILD
   const bool native_statistics = dev->physical_device->renderer_pipeline_statistics;
#else
   const bool native_statistics = dev->physical_device->base.vk.supported_features.pipelineStatisticsQuery;
#endif
   if (!VN_DEBUG(COMPUTE_STATISTICS) || native_statistics)
      return VK_SUCCESS;

   VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   struct vn_compute_statistics *state =
      vk_zalloc(alloc, sizeof(*state), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!state)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   dev->compute_statistics = state;
   state->geometry_output = VN_DEBUG(GEOMETRY_OUTPUT) &&
      vn_physical_device_is_maleoon_920(dev->physical_device) &&
      dev->base.vk.enabled_features.transformFeedback &&
      dev->physical_device->base.vk.properties.transformFeedbackQueries;
   state->clipping_input = state->geometry_output && VN_DEBUG(CLIPPING_INPUT);

   const VkDescriptorSetLayoutBinding bindings[] = {
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
   };
   const VkDescriptorSetLayoutCreateInfo set_layout = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = ARRAY_SIZE(bindings), .pBindings = bindings,
   };
   VkResult result = vn_CreateDescriptorSetLayout(device, &set_layout, alloc, &state->set_layout);
   if (result != VK_SUCCESS)
      return result;

   const VkPushConstantRange push = {
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .size = MAX3(sizeof(struct vn_compute_statistics_push), sizeof(struct vn_statistics_restart_push),
                   sizeof(struct vn_clipping_statistics_push)),
   };
   const VkPipelineLayoutCreateInfo layout = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &state->set_layout,
      .pushConstantRangeCount = 1, .pPushConstantRanges = &push,
   };
   result = vn_CreatePipelineLayout(device, &layout, alloc, &state->layout);
   if (result != VK_SUCCESS)
      return result;

   result = vn_statistics_create_pipeline(dev, accumulate_code, sizeof(accumulate_code), &state->pipeline);
   if (result != VK_SUCCESS)
      return result;
   result = vn_statistics_create_pipeline(dev, restart_code, sizeof(restart_code), &state->restart_pipeline);
   const struct vk_properties *properties = &dev->physical_device->base.vk.properties;
   bool need_draw_mask = VN_DEBUG(INDIRECT_DRAWS);
#ifdef VN_TESS_EXECUTION_BUILD
   need_draw_mask |= dev->base.vk.enabled_features.pipelineStatisticsQuery &&
                     (dev->base.vk.enabled_features.drawIndirectCount ||
                      dev->base.vk.enabled_extensions.KHR_draw_indirect_count);
#endif
   if (result == VK_SUCCESS && need_draw_mask &&
       properties->vendorID == 0x19e5 && properties->deviceID == 0x20001000)
      result = vn_statistics_create_pipeline(dev, draw_mask_code, sizeof(draw_mask_code),
                                             &state->draw_mask_pipeline);
   if (result == VK_SUCCESS && state->clipping_input && VN_DEBUG(CLIPPING_OUTPUT))
      result = vn_statistics_create_pipeline(dev, clipping_code, sizeof(clipping_code), &state->clipping_pipeline);
   if (result != VK_SUCCESS || !dev->base.vk.enabled_features.fragmentStoresAndAtomics)
      return result;

   const VkDescriptorSetLayoutBinding counter = {
      .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
   };
   const VkDescriptorSetLayoutCreateInfo fragment = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &counter,
   };
   return vn_CreateDescriptorSetLayout(device, &fragment, alloc, &state->fragment_layout);
}

static void
vn_indirect_draw_scratch_finish(VkDevice device, const VkAllocationCallbacks *alloc,
                                struct vn_indirect_draw_scratch *scratch)
{
   vn_DestroyDescriptorPool(device, scratch->pool, alloc);
   vn_DestroyBuffer(device, scratch->buffer, alloc);
   vn_FreeMemory(device, scratch->memory, alloc);
   vk_free(alloc, scratch);
}

void
vn_compute_statistics_reset(struct vn_command_buffer *cmd)
{
   if (!cmd->compute_statistics_batches && !cmd->indirect_draw_scratch)
      return;
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   while (cmd->indirect_draw_scratch) {
      struct vn_indirect_draw_scratch *scratch = cmd->indirect_draw_scratch;
      cmd->indirect_draw_scratch = scratch->next;
      vn_indirect_draw_scratch_finish(device, alloc, scratch);
   }

   while (cmd->compute_statistics_batches) {
      struct vn_compute_statistics_batch *batch = cmd->compute_statistics_batches;
      cmd->compute_statistics_batches = batch->next;
      vn_DestroyQueryPool(device, batch->query_pool, alloc);
      vn_DestroyDescriptorPool(device, batch->pool, alloc);
      vn_DestroyBuffer(device, batch->buffer, alloc);
      vn_FreeMemory(device, batch->memory, alloc);
      vk_free(alloc, batch);
   }
}

VkResult
vn_indirect_draw_scratch_create(struct vn_command_buffer *cmd, VkDeviceSize size,
                                VkDescriptorSetLayout set_layout, uint32_t storage_bindings,
                                const struct vn_indirect_draw_scratch **out)
{
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_indirect_draw_scratch *scratch =
      vk_zalloc(alloc, sizeof(*scratch), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!scratch)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
   VkResult result = vn_buffer_create_device_local(dev, alloc, usage, size, &scratch->buffer, &scratch->memory);
   if (result != VK_SUCCESS)
      goto fail;

   const VkDescriptorPoolSize descriptors = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, storage_bindings };
   const VkDescriptorPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &descriptors,
   };
   result = vn_CreateDescriptorPool(device, &pool, alloc, &scratch->pool);
   if (result != VK_SUCCESS)
      goto fail;
   const VkDescriptorSetAllocateInfo set = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = scratch->pool,
      .descriptorSetCount = 1, .pSetLayouts = &set_layout,
   };
   result = vn_AllocateDescriptorSets(device, &set, &scratch->set);
   if (result != VK_SUCCESS)
      goto fail;

   const VkDescriptorBufferInfo buffer = { .buffer = scratch->buffer, .range = size };
   const VkWriteDescriptorSet write = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = scratch->set,
      .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &buffer,
   };
   vn_UpdateDescriptorSets(device, 1, &write, 0, NULL);
   scratch->next = cmd->indirect_draw_scratch;
   cmd->indirect_draw_scratch = scratch;
   *out = scratch;
   return VK_SUCCESS;

fail:
   vn_indirect_draw_scratch_finish(device, alloc, scratch);
   return result;
}

static VkResult
vn_statistics_alloc_set(struct vn_command_buffer *cmd,
                        struct vn_compute_statistics_batch *batch,
                        const VkDescriptorBufferInfo *infos, uint32_t count)
{
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   const VkDescriptorPoolSize descriptors = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 };
   const VkDescriptorPoolCreateInfo descriptor_pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &descriptors,
   };
   VkResult result = vn_CreateDescriptorPool(device, &descriptor_pool, alloc, &batch->pool);
   if (result != VK_SUCCESS)
      return result;
   const VkDescriptorSetAllocateInfo set = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = batch->pool,
      .descriptorSetCount = 1, .pSetLayouts = &dev->compute_statistics->set_layout,
   };
   result = vn_AllocateDescriptorSets(device, &set, &batch->set);
   if (result != VK_SUCCESS)
      return result;
   VkWriteDescriptorSet writes[3];
   assert(count <= ARRAY_SIZE(writes));
   for (uint32_t i = 0; i < count; ++i) {
      writes[i] = (VkWriteDescriptorSet) {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = batch->set, .dstBinding = i, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &infos[i],
      };
   }
   vn_UpdateDescriptorSets(device, count, writes, 0, NULL);
   return VK_SUCCESS;
}

static struct vn_compute_statistics_batch *
vn_statistics_new_batch(struct vn_command_buffer *cmd)
{
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   struct vn_compute_statistics_batch *batch =
      vk_zalloc(alloc, sizeof(*batch), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (batch) {
      batch->next = cmd->compute_statistics_batches;
      cmd->compute_statistics_batches = batch;
   }
   return batch;
}

static VkResult
vn_statistics_batch_create(struct vn_command_buffer *cmd, const struct vn_query_pool *pool,
                           enum vn_statistics_batch_type type, VkQueryPipelineStatisticFlags captured_statistics,
                           const struct vn_statistics_index *index,
                           const struct vn_clipping_statistics_push *clipping,
                           struct vn_compute_statistics_batch **out)
{
   struct vn_compute_statistics_batch *batch = cmd->builder.compute_batch;
   const bool track = type != VN_STATISTICS_RANGE_QUERY;
   if (track && type != VN_STATISTICS_PACKED &&
       !index && !clipping && batch && !batch->restart && batch->type == type &&
       batch->captured_statistics == captured_statistics && batch->count < VN_COMPUTE_STATISTICS_BATCH_SIZE) {
      *out = batch;
      return VK_SUCCESS;
   }

   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   batch = vn_statistics_new_batch(cmd);
   if (!batch)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   batch->type = type;
   batch->captured_statistics = captured_statistics;
   batch->restart = index != NULL;

   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkDevice device = vn_device_to_handle(dev);
   VkDeviceSize size = sizeof(struct vn_statistics_parameters);
   VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
#ifdef VN_TESS_EXECUTION_BUILD
   if (pool->statistics_trace && cmd->builder.statistics_index < VN_STATISTICS_TRACE_SLOTS &&
       (clipping || type == VN_STATISTICS_VERTEX_REPLAY))
      usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
#endif
   if (type == VN_STATISTICS_GEOMETRY_OUTPUT || clipping) {
      uint32_t query_count = VN_COMPUTE_STATISTICS_BATCH_SIZE;
      if (clipping) {
         batch->clipping = *clipping;
         VkDeviceSize capture = vn_clipping_query_offset(clipping);
         if (clipping->flags & VN_CLIPPING_CAPTURE_CURSOR) {
            usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
            capture += 2 * sizeof(uint64_t);
         }
         size = MAX2(size, capture);
         query_count = 1;
      } else {
         size += VN_COMPUTE_STATISTICS_BATCH_SIZE * VN_GEOMETRY_CAPTURE_STRIDE;
      }
      usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
      const VkQueryPoolCreateInfo query = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT,
         .queryCount = query_count,
      };
      const VkResult result = vn_CreateQueryPool(device, &query, alloc, &batch->query_pool);
      if (result != VK_SUCCESS)
         return result;
   }
   VkResult result = vn_buffer_create_device_local(dev, alloc, usage, size, &batch->buffer, &batch->memory);
   if (result != VK_SUCCESS)
      return result;

   const VkDescriptorBufferInfo infos[] = {
      { batch->buffer, 0, VK_WHOLE_SIZE },
      { pool->fb_buf->buf_handle, 0, VK_WHOLE_SIZE },
      index && index->descriptor.range ? index->descriptor :
         (VkDescriptorBufferInfo) { batch->buffer, 0, VK_WHOLE_SIZE },
   };
   result = vn_statistics_alloc_set(cmd, batch, infos, index ? ARRAY_SIZE(infos) : 2);
   if (result != VK_SUCCESS)
      return result;
   if (track) {
      batch->previous_batch = cmd->builder.compute_batch;
      cmd->builder.compute_batch = batch;
   }
   *out = batch;
   return VK_SUCCESS;
}

VkResult
vn_compute_statistics_batch(struct vn_command_buffer *cmd, const struct vn_query_pool *pool,
                            enum vn_statistics_batch_type type, VkQueryPipelineStatisticFlags captured_statistics,
                            const struct vn_statistics_index *index,
                            struct vn_compute_statistics_batch **out)
{
   return vn_statistics_batch_create(cmd, pool, type, captured_statistics, index, NULL, out);
}

VkResult
vn_compute_statistics_capture(struct vn_command_buffer *cmd, const struct vn_query_pool *pool,
                              VkQueryPipelineStatisticFlags captured_statistics,
                              const struct vn_clipping_statistics_push *clipping,
                              struct vn_compute_statistics_batch **out)
{
   return vn_statistics_batch_create(cmd, pool, VN_STATISTICS_CLIPPING_OUTPUT, captured_statistics,
                                     NULL, clipping, out);
}

VkResult
vn_compute_statistics_query_scratch(struct vn_command_buffer *cmd, VkDeviceSize size, VkBuffer *buffer)
{
   struct vn_compute_statistics_batch *batch = vn_statistics_new_batch(cmd);
   if (!batch)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
      VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   VkResult result = vn_buffer_create_device_local(dev, &cmd->base.vk.pool->alloc, usage, size,
                                                   &batch->buffer, &batch->memory);
   if (result == VK_SUCCESS)
      *buffer = batch->buffer;
   return result;
}

VkResult
vn_compute_statistics_copy_query(struct vn_command_buffer *cmd,
                                 const VkDescriptorBufferInfo *src,
                                 const VkDescriptorBufferInfo *dst,
                                 VkDescriptorSet *out)
{
   struct vn_compute_statistics_batch *batch = vn_statistics_new_batch(cmd);
   if (!batch)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   const VkDescriptorBufferInfo infos[] = { *src, *dst };
   VkResult result = vn_statistics_alloc_set(cmd, batch, infos, ARRAY_SIZE(infos));
   if (result == VK_SUCCESS)
      *out = batch->set;
   return result;
}

VkResult
vn_fragment_statistics_pool_init(struct vn_device *dev, struct vn_query_pool *pool)
{
   const VkAllocationCallbacks *alloc = &pool->allocator;
   pool->fragment_sets = vk_zalloc(alloc, (size_t)pool->query_count * sizeof(*pool->fragment_sets),
                                  VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!pool->fragment_sets)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, pool->query_count };
   const VkDescriptorPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = pool->query_count, .poolSizeCount = 1, .pPoolSizes = &size,
   };
   return vn_CreateDescriptorPool(vn_device_to_handle(dev), &info, alloc, &pool->fragment_pool);
}

void
vn_fragment_statistics_pool_fini(struct vn_device *dev, struct vn_query_pool *pool)
{
   if (!pool->fragment_sets)
      return;
   vn_DestroyDescriptorPool(vn_device_to_handle(dev), pool->fragment_pool, &pool->allocator);
   vk_free(&pool->allocator, pool->fragment_sets);
}

VkResult
vn_fragment_statistics_set(struct vn_device *dev, struct vn_query_pool *pool,
                          uint32_t query, VkDescriptorSet *out)
{
   const VkDevice device = vn_device_to_handle(dev);
   simple_mtx_lock(&pool->mutex);
   VkDescriptorSet *set = &pool->fragment_sets[query];
   VkResult result = VK_SUCCESS;
   if (!*set) {
      const VkDescriptorSetAllocateInfo info = {
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool->fragment_pool,
         .descriptorSetCount = 1, .pSetLayouts = &dev->compute_statistics->fragment_layout,
      };
      result = vn_AllocateDescriptorSets(device, &info, set);
      if (result == VK_SUCCESS) {
         const VkDescriptorBufferInfo buffer = {
            pool->fb_buf->buf_handle, query * vn_query_feedback_stride(pool), sizeof(uint64_t),
         };
         const VkWriteDescriptorSet write = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = *set,
            .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &buffer,
         };
         vn_UpdateDescriptorSets(device, 1, &write, 0, NULL);
      }
   }
   *out = *set;
   simple_mtx_unlock(&pool->mutex);
   return result;
}
