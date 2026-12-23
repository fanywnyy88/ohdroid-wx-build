/* SPDX-License-Identifier: MIT */
#include "vn_vertex_replay_runtime.h"

#include "vn_buffer.h"
#include "vn_command_buffer.h"
#include "vn_device.h"
#include "vn_physical_device.h"

static const uint32_t restart_spv[] =
#include "vn_vertex_restart.spv.h"
;

static const uint32_t indirect_spv[] =
#include "vn_vertex_indirect.spv.h"
;

static VkResult
create_helper(struct vn_device *dev, const uint32_t *spirv, size_t size, uint32_t control_size,
              VkPipelineLayout *out_layout, VkPipeline *out_pipeline)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   const VkPushConstantRange control = { VK_SHADER_STAGE_COMPUTE_BIT, 0, control_size };
   const VkPipelineLayoutCreateInfo layout = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &dev->vertex_replay_set_layout,
      .pushConstantRangeCount = 1, .pPushConstantRanges = &control,
   };
   VkResult result = vn_CreatePipelineLayout(device, &layout, alloc, out_layout);
   if (result != VK_SUCCESS)
      return result;
   const VkShaderModuleCreateInfo code = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = size, .pCode = spirv,
   };
   VkShaderModule module;
   result = vn_CreateShaderModule(device, &code, alloc, &module);
   if (result != VK_SUCCESS)
      return result;
   const VkComputePipelineCreateInfo create = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" },
      .layout = *out_layout,
   };
   result = vn_CreateComputePipelines(device, VK_NULL_HANDLE, 1, &create, alloc, out_pipeline);
   vn_DestroyShaderModule(device, module, alloc);
   return result;
}

VkResult
vn_vertex_replay_device_init(struct vn_device *dev)
{
   if (!dev->vertex_replay)
      return VK_SUCCESS;
   const VkDescriptorSetLayoutBinding binding = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
   };
   const VkDescriptorSetLayoutCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1, .pBindings = &binding,
   };
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   VkResult result = vn_CreateDescriptorSetLayout(device, &info, alloc, &dev->vertex_replay_set_layout);
   if (result != VK_SUCCESS || !dev->base.vk.enabled_features.transformFeedback)
      return result;

   result = create_helper(dev, restart_spv, sizeof(restart_spv), sizeof(struct vn_vertex_restart_control),
                          &dev->vertex_restart_layout, &dev->vertex_restart_pipeline);
   if (result != VK_SUCCESS)
      return result;
   return create_helper(dev, indirect_spv, sizeof(indirect_spv), sizeof(struct vn_vertex_indirect_control),
                        &dev->vertex_indirect_layout, &dev->vertex_indirect_pipeline);
}

void
vn_vertex_replay_device_fini(struct vn_device *dev)
{
   const VkDevice device = vn_device_to_handle(dev);
   const VkAllocationCallbacks *alloc = &dev->base.vk.alloc;
   vn_DestroyPipeline(device, dev->vertex_indirect_pipeline, alloc);
   vn_DestroyPipelineLayout(device, dev->vertex_indirect_layout, alloc);
   vn_DestroyPipeline(device, dev->vertex_restart_pipeline, alloc);
   vn_DestroyPipelineLayout(device, dev->vertex_restart_layout, alloc);
   vn_DestroyDescriptorSetLayout(device, dev->vertex_replay_set_layout, alloc);
}

static void
destroy_job(struct vn_command_buffer *cmd, struct vn_vertex_replay_job *job)
{
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   VkDevice device = vk_device_to_handle(cmd->base.vk.pool->base.device);
   vn_DestroyDescriptorPool(device, job->pool, alloc);
   vn_DestroyBuffer(device, job->buffer, alloc);
   vn_FreeMemory(device, job->memory, alloc);
   vk_free(alloc, job);
}

void
vn_vertex_replay_cmd_reset(struct vn_command_buffer *cmd, bool release)
{
   struct vn_vertex_replay_cmd *state = &cmd->vertex_replay;
   for (struct vn_vertex_replay_job *job = state->jobs; job;) {
      struct vn_vertex_replay_job *next = job->next;
      if (release)
         destroy_job(cmd, job);
      else
         job->used = false;
      job = next;
   }
   *state = (struct vn_vertex_replay_cmd) { .jobs = release ? NULL : state->jobs };
}

void
vn_vertex_replay_bind_sets(struct vn_vertex_replay_cmd *state,
                           VkPipelineLayout layout, uint32_t first,
                           uint32_t count, const VkDescriptorSet *sets)
{
   if (first >= ARRAY_SIZE(state->bindings) || count > ARRAY_SIZE(state->bindings) - first)
      return;
   /* Only reuse sets explicitly bound since the last layout change in the
    * ordered tessellation path. A compatible older layout can take the native path.
    */
   if (layout != state->tess_layout) {
      state->tess_layout = layout;
      state->tess_bound_sets = 0;
   }
   for (uint32_t i = 0; i < count; ++i) {
      state->tess_bound_sets |= BITFIELD_BIT(first + i);
      state->bindings[first + i] = (struct vn_vertex_replay_binding) {
         .layout = layout, .set = sets ? sets[i] : VK_NULL_HANDLE,
      };
   }
}

static VkResult
prepare_restart(const struct vn_vertex_replay_cmd *state, const struct vn_device *dev,
                uint64_t count, uint32_t first_instance,
                struct vn_vertex_restart_control *restart, uint64_t *words)
{
   const struct vn_vertex_replay_pipeline *pipeline = state->pipeline;
   if (!pipeline->index_capture || !state->index.bound ||
       (first_instance && (!dev->base.vk.enabled_features.drawIndirectFirstInstance ||
                           pipeline->indirect_instance_restricted)))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   uint32_t marker;
   switch (state->index.type) {
   case VK_INDEX_TYPE_UINT8: marker = UINT8_MAX; break;
   case VK_INDEX_TYPE_UINT16: marker = UINT16_MAX; break;
   case VK_INDEX_TYPE_UINT32: marker = UINT32_MAX; break;
   default: return VK_ERROR_FEATURE_NOT_PRESENT;
   }
   const uint64_t raw = *words;
   const uint64_t replay = raw + 2 * count;
   const uint64_t indirect = replay + count;
   *words = indirect + sizeof(VkDrawIndexedIndirectCommand) / sizeof(uint32_t) + 1;
   if (vn_vertex_restart_byte_offset(0) + *words * sizeof(uint32_t) >
       dev->physical_device->base.vk.properties.maxStorageBufferRange)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   *restart = (struct vn_vertex_restart_control) {
      .raw = raw, .fetch = raw + count, .replay = replay, .indirect = indirect, .marker = marker,
   };
   return VK_SUCCESS;
}

static VkResult
validate_sets(const struct vn_command_buffer *cmd)
{
   const struct vn_vertex_replay_cmd *state = &cmd->vertex_replay;
   const struct vn_vertex_replay_pipeline *pipeline = state->pipeline;
   uint32_t sets = pipeline->descriptor_sets;
   while (sets) {
      const uint32_t index = u_bit_scan(&sets);
      const bool bound = index < ARRAY_SIZE(state->bindings) && state->bindings[index].set;
      const bool compatible = bound && state->bindings[index].layout == pipeline->app_layout;
      if (!compatible) {
#ifdef VN_TESS_EXECUTION_BUILD
         if (VN_DEBUG(MSAA_SECONDARY_REPLAY) && VN_DEBUG(RESULT)) {
            const struct vn_device *dev = vn_device_from_vk(cmd->base.vk.base.device);
            vn_log(dev->instance, "WINETONG_VENUS_MSAA_STATS phase=descriptor cmd=%" PRIu64
                   " set=%u bound=%d reason=%s", cmd->base.id, index, bound, bound ? "layout" : "unbound");
         }
#endif
         return VK_ERROR_FEATURE_NOT_PRESENT;
      }
   }
   return VK_SUCCESS;
}

static VkResult
prepare_job(struct vn_command_buffer *cmd, VkDeviceSize size,
            struct vn_vertex_replay_job **out, bool *reuse_in_recording)
{
   struct vn_vertex_replay_cmd *state = &cmd->vertex_replay;
   struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const struct vk_properties *props = &dev->physical_device->base.vk.properties;
   const VkAllocationCallbacks *alloc = &cmd->base.vk.pool->alloc;
   const VkDevice device = vn_device_to_handle(dev);

   /* Keep storage across recordings and reuse it at ordered draws. Descending
    * sizes keep the most recently allocated class at the start of the list. */
   struct vn_vertex_replay_job *fit = NULL;
   for (struct vn_vertex_replay_job *job = state->jobs; job && job->size >= size; job = job->next)
      fit = job;
   if (fit) {
      *reuse_in_recording = fit->used;
      fit->used = true;
      *out = fit;
      return VK_SUCCESS;
   }

   VkDeviceSize capacity = state->jobs ? state->jobs->size : MIN2(4096, props->maxStorageBufferRange);
   while (capacity < size)
      capacity = MIN2(capacity * 2, props->maxStorageBufferRange);
   struct vn_vertex_replay_job *job = vk_zalloc(alloc, sizeof(*job), VN_DEFAULT_ALIGN,
                                               VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (!job)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   if (dev->vertex_indirect_pipeline)
      usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
   if (dev->compute_statistics)
      usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   if (dev->base.vk.enabled_features.transformFeedback)
      usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
               VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
   VkResult result = vn_buffer_create_device_local(dev, alloc, usage, capacity, &job->buffer, &job->memory);
   if (result != VK_SUCCESS)
      goto fail;
   const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
   const VkDescriptorPoolCreateInfo pool = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size,
   };
   result = vn_CreateDescriptorPool(device, &pool, alloc, &job->pool);
   if (result != VK_SUCCESS)
      goto fail;
   const VkDescriptorSetAllocateInfo set = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = job->pool, .descriptorSetCount = 1,
      .pSetLayouts = &dev->vertex_replay_set_layout,
   };
   result = vn_AllocateDescriptorSets(device, &set, &job->set);
   if (result != VK_SUCCESS)
      goto fail;
   const VkDescriptorBufferInfo buffer = { .buffer = job->buffer, .range = capacity };
   const VkWriteDescriptorSet write = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = job->set, .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffer,
   };
   vn_UpdateDescriptorSets(device, 1, &write, 0, NULL);
   job->size = capacity;
   job->used = true;
   job->next = state->jobs;
   state->jobs = job;
   *out = job;
   *reuse_in_recording = false;
   return VK_SUCCESS;

fail:
   destroy_job(cmd, job);
   return result;
}

VkResult
vn_vertex_replay_prepare(struct vn_command_buffer *cmd,
                         struct vn_vertex_replay_draw *draw,
                         struct vn_vertex_restart_control *restart,
                         struct vn_vertex_replay_job **out,
                         bool *reuse_in_recording)
{
   draw->base_instance = draw->first_instance;
   draw->shared_capture = 0;
   draw->instance_capture_base = 0;
   struct vn_vertex_replay_cmd *state = &cmd->vertex_replay;
   const struct vn_vertex_replay_pipeline *pipeline = state->pipeline;
   const struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const struct vk_properties *props = &dev->physical_device->base.vk.properties;
   const VkResult sets = validate_sets(cmd);
   if (sets != VK_SUCCESS)
      return sets;

   const uint32_t groups = DIV_ROUND_UP((uint64_t)draw->vertex_count, VN_VERTEX_REPLAY_LOCAL_SIZE);
   if (groups > props->maxComputeWorkGroupCount[0] || draw->instance_count > props->maxComputeWorkGroupCount[1])
      return VK_ERROR_FEATURE_NOT_PRESENT;
   const uint64_t vertices = (uint64_t)draw->vertex_count * draw->instance_count;
   const uint32_t capture_words = vn_vertex_replay_capture_words(pipeline, draw);
   const uint32_t stride = pipeline->words_per_vertex + capture_words;
   uint64_t words;
   if (__builtin_mul_overflow(vertices, stride, &words) ||
       props->maxStorageBufferRange < sizeof(*draw) ||
       words > (props->maxStorageBufferRange - sizeof(*draw)) / sizeof(uint32_t))
      return VK_ERROR_FEATURE_NOT_PRESENT;
   if (vertices * capture_words * sizeof(uint32_t) > props->maxTransformFeedbackBufferSize)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   if (vn_vertex_replay_uses_restart(pipeline, draw, cmd->builder.dynamic_restart)) {
      const VkResult result = prepare_restart(state, dev, draw->vertex_count,
                                               draw->first_instance, restart, &words);
      if (result != VK_SUCCESS)
         return result;
      draw->restart_indices = vn_vertex_restart_byte_offset(restart->replay) / sizeof(uint32_t);
   }
   const VkDeviceSize counter = pipeline->counted ? sizeof(uint32_t) : 0;
   const VkDeviceSize limit = pipeline->optional ?
      MIN2(props->maxStorageBufferRange, 4 * 1024 * 1024) : props->maxStorageBufferRange;
   const VkDeviceSize size = sizeof(*draw) + words * sizeof(uint32_t) + counter;
   if (size > limit)
      return VK_ERROR_FEATURE_NOT_PRESENT;
   return prepare_job(cmd, size, out, reuse_in_recording);
}

VkResult
vn_vertex_replay_prepare_indirect_with_inputs(struct vn_command_buffer *cmd,
                                  const struct vn_vertex_replay_draw *draw,
                                  struct vn_vertex_indirect_control *control,
                                  bool split_capture, struct vn_vertex_restart_control *restart,
                                  struct vn_vertex_replay_job **out,
                                  bool *reuse_in_recording)
{
   const struct vn_vertex_replay_cmd *state = &cmd->vertex_replay;
   const struct vn_vertex_replay_pipeline *pipeline = state->pipeline;
   const struct vn_device *dev = vn_device_from_vk(cmd->base.vk.pool->base.device);
   const struct vk_properties *props = &dev->physical_device->base.vk.properties;
   const VkResult sets = validate_sets(cmd);
   if (sets != VK_SUCCESS)
      return sets;

   /* An execution-time draw count has no useful recording-time upper bound.
    * Keep this diagnostic path bounded and have the GPU report overflow.
    */
   const VkDeviceSize limit = MIN2(props->maxStorageBufferRange, 4 * 1024 * 1024);
   const bool use_restart = vn_vertex_replay_uses_restart(pipeline, draw, cmd->builder.dynamic_restart);
   const VkDeviceSize counter = pipeline->counted ? sizeof(uint32_t) : 0;
   VkDeviceSize overhead = sizeof(*draw) + sizeof(struct vn_vertex_indirect_commands) + counter;
   if (use_restart)
      overhead += sizeof(VkDrawIndexedIndirectCommand) + sizeof(uint32_t);
   const uint32_t capture_words = vn_vertex_replay_capture_words(pipeline, draw);
   const uint32_t stride = pipeline->words_per_vertex + capture_words * (split_capture ? 2 : 1);
   if (limit <= overhead || !stride || (capture_words && !pipeline->capture))
      return VK_ERROR_FEATURE_NOT_PRESENT;

   const uint32_t words_per_record = stride + (use_restart ? 3 : 0);
   uint32_t records = (limit - overhead) / (words_per_record * sizeof(uint32_t));
   if (capture_words)
      records = MIN2(records, props->maxTransformFeedbackBufferSize / (capture_words * sizeof(uint32_t)));
   if (!records)
      return VK_ERROR_FEATURE_NOT_PRESENT;

   uint64_t words = (uint64_t)records * stride;
   uint32_t restart_indices = 0;
   if (use_restart) {
      /* The application indirect command already has the same firstInstance
       * restrictions as its attribute capture command.
       */
      const VkResult result = prepare_restart(state, dev, records, 0, restart, &words);
      if (result != VK_SUCCESS)
         return result;
      restart_indices = vn_vertex_restart_byte_offset(restart->replay) / sizeof(uint32_t);
   }
   const uint32_t header_words = sizeof(*draw) / sizeof(uint32_t);
   *control = (struct vn_vertex_indirect_control) {
      .commands = header_words + words,
      .max_records = records,
      .capture_base = capture_words ? header_words + records * pipeline->words_per_vertex : 0,
      .max_groups_x = props->maxComputeWorkGroupCount[0],
      .max_groups_y = props->maxComputeWorkGroupCount[1],
      .indexed = draw->indexed,
      .restart_indices = restart_indices,
      .instance_capture_base = split_capture ? header_words + records * (pipeline->words_per_vertex + capture_words) : 0,
   };
   if (split_capture && use_restart)
      restart->instance_capture = words + offsetof(struct vn_vertex_indirect_commands, instance_capture) / sizeof(uint32_t);
   const VkDeviceSize size = control->commands * sizeof(uint32_t) +
      sizeof(struct vn_vertex_indirect_commands) + counter;
   return prepare_job(cmd, size, out, reuse_in_recording);
}

VkResult
vn_vertex_replay_prepare_indirect(struct vn_command_buffer *cmd,
                                  const struct vn_vertex_replay_draw *draw,
                                  struct vn_vertex_indirect_control *control,
                                  struct vn_vertex_restart_control *restart,
                                  struct vn_vertex_replay_job **out,
                                  bool *reuse_in_recording)
{
   return vn_vertex_replay_prepare_indirect_with_inputs(cmd, draw, control, false, restart, out, reuse_in_recording);
}
