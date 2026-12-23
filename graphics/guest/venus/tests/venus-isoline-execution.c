/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_ISOLINE_EXECUTION"
#include "vulkan-render-test.h"
#include "../vn_tess_execution.h"
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

enum {
    WIDTH = 64, HEIGHT = 32, IMAGE_BYTES = WIDTH * HEIGHT * 4,
    PATCHES = 3, ACTIVE_PATCHES = 2, LINES = 4, SEGMENTS = 4,
    POINTS = LINES * (SEGMENTS + 1), OUTPUT_START = 40,
    INDEX_COUNT = ACTIVE_PATCHES * LINES * SEGMENTS * 2,
    PADDED_BINDING = 3, PADDED_BASE = 4, PADDED_ATTRIBUTE = 8, PADDED_STRIDE = 24,
};
static const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;

enum {
    NATIVE_VERTEX_BINDING = 2, NATIVE_VALUE_BINDING = 5,
    NATIVE_VERTEX_STRIDE = 16, NATIVE_VALUE_STRIDE = 4, NATIVE_CAPTURE_WORDS = 7,
};

struct native_input_vertex {
    float position[2];
    uint8_t normalized[2];
    int16_t signed_offset;
};

static const VkVertexInputBindingDescription native_input_bindings[] = {
    { .binding = NATIVE_VERTEX_BINDING }, { .binding = NATIVE_VALUE_BINDING },
};
static const VkVertexInputAttributeDescription native_input_attributes[] = {
    { 0, NATIVE_VERTEX_BINDING, VK_FORMAT_R32G32_SFLOAT, offsetof(struct native_input_vertex, position) },
    { 1, NATIVE_VERTEX_BINDING, VK_FORMAT_R8G8_UNORM, offsetof(struct native_input_vertex, normalized) },
    { 2, NATIVE_VERTEX_BINDING, VK_FORMAT_R16_SINT, offsetof(struct native_input_vertex, signed_offset) },
    { 3, NATIVE_VALUE_BINDING, VK_FORMAT_R16_UINT, 0 },
};
static const VkPipelineVertexInputStateCreateInfo native_input_layout = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = native_input_bindings,
    .vertexAttributeDescriptionCount = 4, .pVertexAttributeDescriptions = native_input_attributes,
};

static VkPipeline graphics_pipeline_last_stage(VkDevice device, VkPipelineLayout layout, VkShaderModule vertex,
                                               VkShaderModule control, VkShaderModule evaluation, VkShaderModule geometry,
                                               VkShaderModule fragment, VkFormat depth_stencil_format,
                                               VkPrimitiveTopology replay_topology, unsigned vertex_stride,
                                               uint32_t patch_control_points, bool padded_input,
                                               const VkPipelineVertexInputStateCreateInfo *layout_override)
{
    const bool native = control != VK_NULL_HANDLE;
    const bool runtime_replay = !native && vertex_stride == VN_TESS_RASTER_VERTEX_VECTORS * sizeof(float[4]);
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = geometry ? VK_SHADER_STAGE_GEOMETRY_BIT : VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = geometry ? geometry : fragment, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
          .module = control, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
          .module = evaluation, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fragment, .pName = "main" },
    };
    const VkVertexInputBindingDescription binding = {
        .binding = padded_input ? PADDED_BINDING : 0, .stride = padded_input ? 0 : vertex_stride,
    };
    const VkVertexInputAttributeDescription attributes[] = {
        { .binding = binding.binding, .offset = padded_input ? PADDED_ATTRIBUTE : 0,
          .format = native ? VK_FORMAT_R32G32B32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT },
        { .location = 1, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .offset = 4 * sizeof(float) },
        { .location = 2, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .offset = 8 * sizeof(float) },
    };
    const VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = native ? 1 : runtime_replay ? 3 : 2, .pVertexAttributeDescriptions = attributes,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = native ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : replay_topology,
    };
    const VkPipelineTessellationStateCreateInfo tessellation = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, .patchControlPoints = patch_control_points,
    };
    const VkViewport viewport = { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 };
    const VkRect2D area = { .extent = { WIDTH, HEIGHT } };
    const VkPipelineViewportStateCreateInfo viewport_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &area,
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1,
        .rasterizerDiscardEnable = !fragment,
    };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = depth_stencil_format == VK_FORMAT_UNDEFINED ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT,
    };
    const VkStencilOpState stencil = {
        .failOp = VK_STENCIL_OP_KEEP, .passOp = VK_STENCIL_OP_DECREMENT_AND_CLAMP, .depthFailOp = VK_STENCIL_OP_KEEP,
        .compareOp = VK_COMPARE_OP_LESS_OR_EQUAL, .compareMask = 0xff, .writeMask = 0xff, .reference = 1,
    };
    const VkPipelineDepthStencilStateCreateInfo depth_stencil = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS,
        .stencilTestEnable = VK_TRUE, .front = stencil, .back = stencil,
    };
    const VkPipelineColorBlendAttachmentState color = { .colorWriteMask = 15 };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &color,
    };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = fragment || geometry ? 1 : 0,
        .pColorAttachmentFormats = fragment || geometry ? &format : NULL,
        .depthAttachmentFormat = depth_stencil_format, .stencilAttachmentFormat = depth_stencil_format,
    };
    VkPipelineShaderStageCreateInfo selected[5];
    const uint32_t base_stages = native ? 4 : (geometry || fragment ? 2 : 1);
    memcpy(selected, stages, base_stages * sizeof(*selected));
    if (geometry && fragment)
        selected[base_stages] = stages[4];
    const VkDynamicState dynamic_stride = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 1, .pDynamicStates = &dynamic_stride,
    };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
        .stageCount = base_stages + (geometry && fragment), .pStages = selected,
        .pVertexInputState = layout_override ? layout_override : &vertex_input, .pInputAssemblyState = &assembly,
        .pTessellationState = native ? &tessellation : NULL, .pViewportState = &viewport_state,
        .pDynamicState = padded_input || layout_override ? &dynamic : NULL,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pColorBlendState = &blend, .layout = layout,
        .pDepthStencilState = depth_stencil_format == VK_FORMAT_UNDEFINED ? NULL : &depth_stencil,
    };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "graphics-pipeline");
    return pipeline;
}

static VkPipeline graphics_pipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule vertex,
                                    VkShaderModule control, VkShaderModule evaluation, VkShaderModule fragment,
                                    VkFormat depth_stencil_format, VkPrimitiveTopology replay_topology, unsigned vertex_stride)
{
    return graphics_pipeline_last_stage(device, layout, vertex, control, evaluation, VK_NULL_HANDLE, fragment,
                                        depth_stencil_format, replay_topology, vertex_stride, VN_TESS_FIXTURE_CONTROL_POINTS, false, NULL);
}

static VkPipeline compute_pipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule shader)
{
    const VkComputePipelineCreateInfo create = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = layout,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" },
    };
    VkPipeline pipeline;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &pipeline), "compute-pipeline");
    return pipeline;
}

static void memory_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkAccessFlags write,
                           VkPipelineStageFlags dst, VkAccessFlags read)
{
    const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = write, .dstAccessMask = read };
    vkCmdPipelineBarrier(cmd, src, dst, 0, 1, &barrier, 0, NULL, 0, NULL);
}

static void begin_color(VkCommandBuffer cmd, struct target target, bool clear)
{
    const VkImageSubresourceRange range = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1 };
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = clear ? 0 : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target.image, .subresourceRange = range,
    };
    vkCmdPipelineBarrier(cmd, clear ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
    const VkRenderingAttachmentInfo attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = target.view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { .extent = { WIDTH, HEIGHT } },
        .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &attachment,
    };
    vkCmdBeginRendering(cmd, &rendering);
}

static void read_color(VkCommandBuffer cmd, struct target target, VkBuffer readback)
{
    const VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target.image,
        .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1 },
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
    const VkBufferImageCopy region = {
        .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1 },
        .imageExtent = { WIDTH, HEIGHT, 1 },
    };
    vkCmdCopyImageToBuffer(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &region);
}

static void draw_and_read(VkCommandBuffer cmd, struct target target, VkPipeline pipeline, VkBuffer data,
                          VkBuffer index, VkBuffer readback)
{
    begin_color(cmd, target, true);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDeviceSize offset = index ? OUTPUT_START * 4 * sizeof(float) : 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &data, &offset);
    if (index) {
        vkCmdBindIndexBuffer(cmd, index, 0, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(cmd, INDEX_COUNT, 1, 0, 0, 0);
    } else {
        vkCmdDraw(cmd, PATCHES * 4, 1, 0, 0);
    }
    vkCmdEndRendering(cmd);
    read_color(cmd, target, readback);
}

static void begin(VkCommandBuffer cmd)
{
    const VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &info), "begin");
}

static void submit_commands(VkDevice device, VkQueue queue, VkCommandBuffer cmd, bool synchronization2,
                            uint64_t fence_timeout_ns)
{
    check(vkEndCommandBuffer(cmd), "end");
    const VkFenceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence done;
    check(vkCreateFence(device, &info, NULL, &done), "fence");
    if (synchronization2) {
        const VkCommandBufferSubmitInfo commands = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd,
        };
        const VkSubmitInfo2 submit = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &commands,
        };
        check(vkQueueSubmit2(queue, 1, &submit, done), "submit2");
    } else {
        const VkSubmitInfo submit = {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
        };
        check(vkQueueSubmit(queue, 1, &submit, done), "submit");
    }
    check(vkWaitForFences(device, 1, &done, VK_TRUE, fence_timeout_ns), "wait");
    vkDestroyFence(device, done, NULL);
}

static void submit(VkDevice device, VkQueue queue, VkCommandBuffer cmd)
{
    submit_commands(device, queue, cmd, false, UINT64_C(10000000000));
}

struct compute_resources {
    VkPipelineLayout layout;
    VkDescriptorSet set;
    VkDescriptorPool pool;
    VkDescriptorSetLayout set_layout;
};

static struct compute_resources allocate_shader_resources(VkDevice device,
    const VkDescriptorSetLayoutBinding *bindings, uint32_t binding_count,
    const VkDescriptorPoolSize *sizes, uint32_t size_count, uint32_t push_size)
{
    const VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = binding_count, .pBindings = bindings };
    struct compute_resources resources;
    check(vkCreateDescriptorSetLayout(device, &set_info, NULL, &resources.set_layout), "descriptor-layout");
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = size_count, .pPoolSizes = sizes };
    check(vkCreateDescriptorPool(device, &pool_info, NULL, &resources.pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = resources.pool, .descriptorSetCount = 1, .pSetLayouts = &resources.set_layout };
    check(vkAllocateDescriptorSets(device, &alloc, &resources.set), "descriptor-set");
    const VkPushConstantRange range = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = push_size };
    const VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &resources.set_layout,
        .pushConstantRangeCount = push_size != 0, .pPushConstantRanges = &range };
    check(vkCreatePipelineLayout(device, &layout, NULL, &resources.layout), "pipeline-layout");
    return resources;
}

static struct compute_resources compute_resources(VkDevice device, struct buffer data, struct buffer counters,
                                                  struct buffer constants, uint32_t push_size)
{
    const bool with_resources = constants.handle != VK_NULL_HANDLE;
    const VkDescriptorSetLayoutBinding bindings[] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 640, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT },
    };
    const VkDescriptorPoolSize pool_sizes[] = {
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 },
    };
    struct compute_resources resources = allocate_shader_resources(device, bindings, 2 + with_resources,
        pool_sizes, 1 + with_resources, push_size);
    const VkDescriptorSet set = resources.set;
    const VkDescriptorBufferInfo buffers[] = {
        { .buffer = data.handle, .range = VK_WHOLE_SIZE },
        { .buffer = counters.handle, .range = VK_WHOLE_SIZE },
        { .buffer = constants.handle, .range = VK_WHOLE_SIZE },
    };
    const VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .pBufferInfo = &buffers[0] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .pBufferInfo = &buffers[1] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 640,
          .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 1, .pBufferInfo = &buffers[2] },
    };
    vkUpdateDescriptorSets(device, 2 + with_resources, writes, 0, NULL);
    return resources;
}

struct command_resources {
    VkCommandPool pool;
    VkCommandBuffer cmd;
};

static struct command_resources command_resources(VkDevice device, uint32_t family)
{
    const VkCommandPoolCreateInfo command_pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family,
    };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &command_pool_info, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo command_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &command_info, &cmd), "command-buffer");
    return (struct command_resources){ pool, cmd };
}

static void destroy_buffer(VkDevice device, struct buffer buffer)
{
    vkUnmapMemory(device, buffer.memory);
    vkDestroyBuffer(device, buffer.handle, NULL);
    vkFreeMemory(device, buffer.memory, NULL);
}

static void destroy_target(VkDevice device, struct target target)
{
    vkDestroyImageView(device, target.view, NULL);
    vkDestroyImage(device, target.image, NULL);
    vkFreeMemory(device, target.memory, NULL);
}

static void destroy_compute_resources(VkDevice device, struct compute_resources resources)
{
    vkDestroyPipelineLayout(device, resources.layout, NULL);
    vkDestroyDescriptorPool(device, resources.pool, NULL);
    vkDestroyDescriptorSetLayout(device, resources.set_layout, NULL);
}

enum { MAX_BATCHES = 4 };

struct batch_commands {
    VkDrawIndexedIndirectCommand input;
    VkDrawIndexedIndirectCommand draw;
    uint32_t available;
    uint32_t processed;
};

struct batch_settings {
    uint32_t operation;
    uint32_t instances;
    uint32_t first;
    uint32_t capacity;
};

struct batch_render {
    struct compute_resources resources;
    VkPipeline generate;
    VkPipeline draw;
    VkQueryPool queries;
    struct target target;
    struct target depth_stencil;
    struct target resolved;
    struct buffer scratch;
    struct buffer state;
    VkBuffer index;
    struct buffer pixels;
    const float (*vertices)[16];
    unsigned capacity;
};

static void begin_batch_render(VkCommandBuffer cmd, const struct batch_render *setup, bool clear, bool resolve)
{
    if (!setup->depth_stencil.image) {
        begin_color(cmd, setup->target, clear);
        return;
    }

    const VkImageAspectFlags depth_aspects = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    const VkImageMemoryBarrier barriers[] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = clear ? 0 : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          .oldLayout = clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = setup->target.image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = clear ? 0 : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          .oldLayout = clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
          .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = setup->depth_stencil.image, .subresourceRange = { depth_aspects, 0, 1, 0, 1 } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = setup->resolved.image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
    };
    vkCmdPipelineBarrier(cmd, clear ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : stages, stages, 0, 0, NULL, 0, NULL,
                         resolve ? 3 : 2, barriers);
    const VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = setup->target.view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .resolveMode = resolve ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_NONE,
        .resolveImageView = resolve ? setup->resolved.view : VK_NULL_HANDLE,
        .resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingAttachmentInfo depth_stencil = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = setup->depth_stencil.view,
        .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .clearValue.depthStencil = { 1.0, 2 },
        .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { .extent = { WIDTH, HEIGHT } }, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthAttachment = &depth_stencil,
        .pStencilAttachment = &depth_stencil,
    };
    vkCmdBeginRendering(cmd, &rendering);
}

static void finish_batch_color(VkCommandBuffer cmd, const struct batch_render *setup)
{
    if (setup->resolved.image) {
        begin_batch_render(cmd, setup, false, true);
        vkCmdEndRendering(cmd);
    }
    const struct target resolved = setup->resolved.image ? setup->resolved : setup->target;
    read_color(cmd, resolved, setup->pixels.handle);
}

static void emit_seed(VkCommandBuffer cmd, VkPipeline generate, struct compute_resources resources,
                      unsigned instances, unsigned operation)
{
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, generate);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, resources.layout, 0, 1, &resources.set, 0, NULL);
    const struct batch_settings seed = { .operation = operation, .instances = instances };
    vkCmdPushConstants(cmd, resources.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(seed), &seed);
    vkCmdDispatch(cmd, 1, 1, 1);
    memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                   VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
}

static void record_seed(VkCommandBuffer cmd, VkPipeline generate, struct compute_resources resources, unsigned instances)
{
    check(vkResetCommandBuffer(cmd, 0), "seed-reset");
    begin(cmd);
    emit_seed(cmd, generate, resources, instances, 0);
    check(vkEndCommandBuffer(cmd), "seed-end");
}

static void verify_batch_vertices(const float (*generated)[16], const float (*expected)[16], unsigned count)
{
    for (unsigned item = 0; item < count; item++) {
        for (unsigned field = 0; field < 16; field++) {
            const float difference = generated[item][field] - expected[item][field];
            require(difference >= -1e-7f && difference <= 1e-7f, "batch-vertex-order");
        }
    }
}

static void emit_draw_batch(VkCommandBuffer cmd, const struct batch_render *setup,
                            unsigned first, unsigned capacity, unsigned slot)
{
    const struct batch_settings batch = { .operation = setup->depth_stencil.image ? 2 : 1,
                                          .first = first, .capacity = capacity };
    memory_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    vkCmdResetQueryPool(cmd, setup->queries, slot, 1);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, setup->generate);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, setup->resources.layout, 0, 1, &setup->resources.set, 0, NULL);
    vkCmdPushConstants(cmd, setup->resources.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(batch), &batch);
    vkCmdDispatch(cmd, capacity, 1, 1);
    memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                   VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT);
    begin_batch_render(cmd, setup, first == 0, false);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, setup->draw);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &setup->scratch.handle, &offset);
    vkCmdBindIndexBuffer(cmd, setup->index, 0, VK_INDEX_TYPE_UINT16);
    vkCmdBeginQuery(cmd, setup->queries, slot, VK_QUERY_CONTROL_PRECISE_BIT);
    vkCmdDrawIndexedIndirect(cmd, setup->state.handle, offsetof(struct batch_commands, draw), 1, 0);
    vkCmdEndQuery(cmd, setup->queries, slot);
    vkCmdEndRendering(cmd);
}

static void record_draw_batch(VkCommandBuffer cmd, const struct batch_render *setup,
                              unsigned first, unsigned slot)
{
    check(vkResetCommandBuffer(cmd, 0), "batch-reset");
    begin(cmd);
    emit_draw_batch(cmd, setup, first, setup->capacity, slot);
}

static unsigned draw_batches(VkDevice device, VkQueue queue, VkCommandBuffer cmd, const struct batch_render *setup,
                             unsigned instance_count, bool publish)
{
    struct batch_commands *values = setup->state.data;
    const unsigned capacity = setup->capacity;
    unsigned batches = 0;
    for (unsigned first = 0; first < instance_count; first += capacity) {
        const unsigned remaining = instance_count - first;
        const unsigned count = remaining > capacity ? capacity : remaining;
        const bool last = count == remaining;
        record_draw_batch(cmd, setup, first, batches);
        if (last && publish) {
            finish_batch_color(cmd, setup);
            memory_barrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            vkCmdFillBuffer(cmd, setup->state.handle, offsetof(struct batch_commands, available), sizeof(uint32_t), 1);
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        }
        submit(device, queue, cmd);
        require(values->available == (last && publish) && values->processed == first + count, "batch-result-status");
        require(values->draw.indexCount == count * 2 && values->draw.instanceCount == 1, "batch-draw-command");
        verify_batch_vertices(setup->scratch.data, setup->vertices + first, count);
        batches++;
    }

    return batches;
}

enum batch_grouping { NO_GROUP, SEPARATE_BATCHES, SHARED_BATCH };

struct batch_queue_job {
    VkDevice device;
    VkQueue queue;
    const struct batch_render *render;
    VkCommandBuffer prefix;
    VkCommandBuffer batch;
    VkCommandBuffer suffix;
    VkCommandBuffer bridge;
    VkCommandBuffer consumer;
    VkSemaphore gate;
    VkSemaphore finished;
    VkFence completion;
    VkFence consumed;
    struct buffer query_copy;
    uint64_t epoch;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool enqueue_consumer;
    bool prefix_enqueued;
    bool batches_finished;
    bool allow_suffix;
};

static VkFence batch_fence(VkDevice device)
{
    const VkFenceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(device, &info, NULL, &fence), "batch-fence");
    return fence;
}

static void batch_wait(VkDevice device, VkFence fence)
{
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)), "batch-fence-wait");
}

static void batch_signal(VkDevice device, VkQueue queue, VkSemaphore gate, uint64_t value)
{
    if (queue) {
        const VkTimelineSemaphoreSubmitInfo timeline = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
            .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &value };
        const VkSubmitInfo release = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &timeline,
            .signalSemaphoreCount = 1, .pSignalSemaphores = &gate };
        check(vkQueueSubmit(queue, 1, &release, VK_NULL_HANDLE), "signal-from-second-queue");
    } else {
        const VkSemaphoreSignalInfo signal = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
            .semaphore = gate, .value = value };
        check(vkSignalSemaphore(device, &signal), "signal-from-host");
    }
}

static void batch_submit_wait(VkQueue queue, VkCommandBuffer cmd, VkSemaphore semaphore, uint64_t value,
                              VkPipelineStageFlags scope, VkFence fence)
{
    const VkTimelineSemaphoreSubmitInfo timeline = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &value };
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &timeline,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &semaphore, .pWaitDstStageMask = &scope,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, fence), "batch-submit-wait");
}

static void emit_batch_suffix(VkCommandBuffer cmd, const struct batch_render *render,
                              VkBuffer query_copy, unsigned first, unsigned batches)
{
    memory_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    finish_batch_color(cmd, render);
    vkCmdCopyQueryPoolResults(cmd, render->queries, first, batches, query_copy, first * 2 * sizeof(uint64_t),
                              2 * sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    vkCmdFillBuffer(cmd, render->state.handle, offsetof(struct batch_commands, available), sizeof(uint32_t), 1);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
}

static void record_batch_suffix(VkCommandBuffer cmd, const struct batch_render *render,
                                VkBuffer query_copy, unsigned batches)
{
    check(vkResetCommandBuffer(cmd, 0), "ordered-reset-suffix");
    begin(cmd);
    emit_batch_suffix(cmd, render, query_copy, 0, batches);
    check(vkEndCommandBuffer(cmd), "ordered-end-suffix");
}

static void *execute_batch_job(void *opaque)
{
    struct batch_queue_job *job = opaque;
    const VkFence prefix_done = batch_fence(job->device);
    batch_submit_wait(job->queue, job->prefix, job->gate, job->epoch, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, prefix_done);
    require(vkGetFenceStatus(job->device, prefix_done) == VK_NOT_READY, "ordered-prefix-waits-on-gate");
    require(!pthread_mutex_lock(&job->mutex), "ordered-prefix-lock");
    job->prefix_enqueued = true;
    require(!pthread_cond_broadcast(&job->condition), "ordered-notify-prefix");
    require(!pthread_mutex_unlock(&job->mutex), "ordered-prefix-unlock");
    batch_wait(job->device, prefix_done);
    vkDestroyFence(job->device, prefix_done, NULL);
    const struct batch_commands *state = job->render->state.data;
    require(state->input.indexCount == 2 && state->input.instanceCount == 17 && state->input.firstInstance == 11 &&
            state->available == 0 && state->processed == 0, "ordered-gpu-generated-input");
    const unsigned batches = draw_batches(job->device, job->queue, job->batch, job->render, state->input.instanceCount, false);
    require(batches == MAX_BATCHES, "ordered-batch-count");

    // Hold the suffix while the caller checks that an internal completion cannot satisfy its fence or semaphore.
    require(!pthread_mutex_lock(&job->mutex), "ordered-lock");
    job->batches_finished = true;
    require(!pthread_cond_broadcast(&job->condition), "ordered-notify-batches");
    while (!job->allow_suffix)
        require(!pthread_cond_wait(&job->condition, &job->mutex), "ordered-wait-suffix");
    require(job->enqueue_consumer, "ordered-enqueued-consumer");
    require(!pthread_mutex_unlock(&job->mutex), "ordered-unlock");

    record_batch_suffix(job->suffix, job->render, job->query_copy.handle, batches);
    const VkTimelineSemaphoreSubmitInfo signals = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &job->epoch };
    const VkSubmitInfo tail_submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &signals,
        .commandBufferCount = 1, .pCommandBuffers = &job->suffix, .signalSemaphoreCount = 1, .pSignalSemaphores = &job->finished };
    check(vkQueueSubmit(job->queue, 1, &tail_submit, job->completion), "ordered-submit-suffix");
    batch_submit_wait(job->queue, job->consumer, job->finished, job->epoch, VK_PIPELINE_STAGE_TRANSFER_BIT, job->consumed);
    return NULL;
}

static void enqueue_driver_batches(const struct batch_queue_job *job,
                                   const struct command_resources *batches, enum batch_grouping grouping)
{
    VkCommandBufferSubmitInfo commands[MAX_BATCHES + 2];
    commands[0] = (VkCommandBufferSubmitInfo) {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = job->prefix,
    };
    unsigned command_count = 1;
    if (grouping == SHARED_BATCH) {
        const VkCommandBuffer shared[] = { job->batch, job->prefix, job->bridge, job->suffix, job->consumer };
        command_count = sizeof(shared) / sizeof(*shared);
        for (unsigned i = 0; i < command_count; ++i) {
            commands[i] = (VkCommandBufferSubmitInfo) {
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = shared[i],
            };
        }
    } else if (batches) {
        command_count = MAX_BATCHES + 2;
        for (unsigned i = 0; i < MAX_BATCHES; i++) {
            commands[i + 1] = (VkCommandBufferSubmitInfo) {
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = batches[i].cmd,
            };
        }
        commands[MAX_BATCHES + 1] = (VkCommandBufferSubmitInfo) {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = job->suffix,
        };
    }
    const VkSemaphoreSubmitInfo wait = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = job->gate, .value = job->epoch,
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
    const VkSemaphoreSubmitInfo signal = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = job->finished, .value = job->epoch, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
    const VkSubmitInfo2 split = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &wait,
        .commandBufferInfoCount = command_count, .pCommandBufferInfos = commands,
        .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &signal };
    VkCommandBufferSubmitInfo consumer = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = job->consumer,
    };
    VkSubmitInfo2 later = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .commandBufferInfoCount = 1, .pCommandBufferInfos = &consumer };
    if (grouping == SEPARATE_BATCHES) {
        const VkSubmitInfo2 group[] = { split, later };
        check(vkQueueSubmit2(job->queue, 2, group, job->completion), "venus-submit-batch-group");
    } else {
        check(vkQueueSubmit2(job->queue, 1, &split, job->completion), "venus-split-submit");
        /* Reuse the caller-owned array before the gate opens. */
        commands[0] = consumer;
        if (grouping == NO_GROUP) {
            later.pCommandBufferInfos = commands;
            check(vkQueueSubmit2(job->queue, 1, &later, job->consumed), "venus-queued-consumer");
        }
    }
    uint64_t signaled;
    check(vkGetSemaphoreCounterValue(job->device, job->finished, &signaled), "venus-pending-timeline");
    require(signaled == job->epoch - 1 &&
            vkGetFenceStatus(job->device, job->completion) == VK_NOT_READY, "venus-pending-application-sync");
}

static void enqueue_legacy_batch(const struct batch_queue_job *job, VkSemaphore second_signal,
                                 enum batch_grouping grouping)
{
    const uint64_t signal_values[] = { job->epoch, job->epoch * 7 };
    const VkSemaphore semaphores[] = { job->finished, second_signal };
    const uint32_t wait_device = 0, signal_devices[] = { 0, 0 };
    const uint32_t command_masks[] = { 1, 1, 1, 1, 1 };
    const VkDeviceGroupSubmitInfo devices = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO,
        .waitSemaphoreCount = 1, .pWaitSemaphoreDeviceIndices = &wait_device,
        .commandBufferCount = sizeof(command_masks) / sizeof(*command_masks), .pCommandBufferDeviceMasks = command_masks,
        .signalSemaphoreCount = 2, .pSignalSemaphoreDeviceIndices = signal_devices,
    };
    const VkProtectedSubmitInfo protection = { .sType = VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO,
        .pNext = &devices, .protectedSubmit = VK_FALSE };
    const VkTimelineSemaphoreSubmitInfo timeline = {
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .pNext = grouping == SHARED_BATCH ? &protection : NULL,
        .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &job->epoch,
        .signalSemaphoreValueCount = 2, .pSignalSemaphoreValues = signal_values,
    };
    const VkPipelineStageFlags wait_scope = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkCommandBuffer shared[] = { job->batch, job->prefix, job->bridge, job->suffix, job->consumer };
    const VkSubmitInfo split = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &timeline,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &job->gate, .pWaitDstStageMask = &wait_scope,
        .commandBufferCount = grouping == SHARED_BATCH ? sizeof(shared) / sizeof(*shared) : 1,
        .pCommandBuffers = grouping == SHARED_BATCH ? shared : &job->prefix,
        .signalSemaphoreCount = 2, .pSignalSemaphores = semaphores,
    };
    const VkSubmitInfo later = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &job->consumer,
    };
    if (grouping == SEPARATE_BATCHES) {
        const VkSubmitInfo group[] = { split, later };
        check(vkQueueSubmit(job->queue, 2, group, job->completion), "venus-legacy-submit-batch-group");
    } else {
        check(vkQueueSubmit(job->queue, 1, &split, job->completion), "venus-legacy-split-submit");
        if (grouping == NO_GROUP)
            check(vkQueueSubmit(job->queue, 1, &later, job->consumed), "venus-legacy-queued-consumer");
    }
    uint64_t signaled[2];
    check(vkGetSemaphoreCounterValue(job->device, semaphores[0], &signaled[0]), "venus-legacy-pending-timeline");
    check(vkGetSemaphoreCounterValue(job->device, semaphores[1], &signaled[1]), "venus-legacy-pending-second-timeline");
    require(signaled[0] == job->epoch - 1 && signaled[1] == (job->epoch - 1) * 7 &&
            vkGetFenceStatus(job->device, job->completion) == VK_NOT_READY &&
            vkGetFenceStatus(job->device, job->consumed) == VK_NOT_READY, "venus-legacy-pending-application-sync");
}

static void record_one_time_batch(const struct batch_queue_job *job, bool shared)
{
    VkCommandBuffer cmd = job->prefix;
    const struct batch_render *render = job->render;
    const VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &info), "venus-record-begin");
    if (!shared)
        emit_seed(cmd, render->generate, render->resources, 17, 0);
    unsigned first = 0;
    for (unsigned slot = 0; slot < MAX_BATCHES; slot++) {
        const unsigned capacity = render->capacity - (job->epoch == 2 && slot == 0);
        emit_draw_batch(cmd, render, first, capacity, slot);
        first += capacity;
        if (shared && slot == 0) {
            check(vkEndCommandBuffer(cmd), "venus-record-first-cut");
            cmd = job->suffix;
            check(vkBeginCommandBuffer(cmd, &info), "venus-record-next-cut");
        }
    }
    const unsigned first_query = shared ? 1 : 0;
    emit_batch_suffix(cmd, render, job->query_copy.handle, first_query, MAX_BATCHES - first_query);
    check(vkEndCommandBuffer(cmd), "venus-record-end");
}

static void run_ordered_batches(VkPhysicalDevice physical, VkDevice device, VkQueue queue, VkQueue signal_queue,
                                uint32_t family, const struct batch_render *render, const void *expected_pixels,
                                uint64_t expected_samples, bool driver_submit, bool recorded, bool legacy_submit,
                                enum batch_grouping grouping)
{
    const struct command_resources prefix = command_resources(device, family);
    const struct command_resources batch = command_resources(device, family);
    const struct command_resources suffix = command_resources(device, family);
    const struct command_resources consumer = command_resources(device, family);
    const bool shared = grouping == SHARED_BATCH;
    const struct command_resources bridge = shared ? command_resources(device, family) : (struct command_resources){0};
    const VkSemaphoreTypeCreateInfo type = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
    };
    const VkSemaphoreCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type };
    VkSemaphore gate, finished, second_signal = VK_NULL_HANDLE;
    check(vkCreateSemaphore(device, &info, NULL, &gate), "ordered-gate-semaphore");
    check(vkCreateSemaphore(device, &info, NULL, &finished), "ordered-completed-semaphore");
    if (legacy_submit)
        check(vkCreateSemaphore(device, &info, NULL, &second_signal), "ordered-second-completed-semaphore");
    const VkDeviceSize query_bytes = MAX_BATCHES * 2 * sizeof(uint64_t);
    const struct buffer query_copy = create_buffer(physical, device, query_bytes,
                                                  VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer observed = create_buffer(physical, device, query_bytes + 2 * sizeof(uint32_t),
                                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    if (!recorded)
        record_seed(prefix.cmd, render->generate, render->resources, 17);
    if (shared) {
        record_seed(batch.cmd, render->generate, render->resources, 17);
        begin(bridge.cmd);
        memory_barrier(bridge.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        vkCmdCopyQueryPoolResults(bridge.cmd, render->queries, 0, 1, query_copy.handle, 0,
                                  2 * sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        check(vkEndCommandBuffer(bridge.cmd), "ordered-end-bridge");
    }
    begin(consumer.cmd);
    memory_barrier(consumer.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    const VkBufferCopy query_region = { .size = query_bytes };
    const VkBufferCopy marker = { .srcOffset = offsetof(struct batch_commands, available),
        .dstOffset = query_bytes, .size = 2 * sizeof(uint32_t) };
    vkCmdCopyBuffer(consumer.cmd, query_copy.handle, observed.handle, 1, &query_region);
    vkCmdCopyBuffer(consumer.cmd, render->state.handle, observed.handle, 1, &marker);
    memory_barrier(consumer.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    check(vkEndCommandBuffer(consumer.cmd), "ordered-end-consumer");
    const VkFence completion = batch_fence(device);
    const VkFence consumed = batch_fence(device);

    struct command_resources driver_batches[MAX_BATCHES] = { 0 };
    if (driver_submit && !recorded) {
        for (unsigned slot = 0; slot < MAX_BATCHES; slot++) {
            driver_batches[slot] = command_resources(device, family);
            record_draw_batch(driver_batches[slot].cmd, render, slot * render->capacity, slot);
            check(vkEndCommandBuffer(driver_batches[slot].cmd), "venus-end-batch");
        }
        record_batch_suffix(suffix.cmd, render, query_copy.handle, MAX_BATCHES);
    }

    for (uint64_t epoch = 1; epoch <= 2; epoch++) {
        const VkFence fences[] = { completion, consumed };
        check(vkResetFences(device, 2, fences), "ordered-reset-fences");
        memset(query_copy.data, 0, query_bytes);
        memset(observed.data, 0, query_bytes + 2 * sizeof(uint32_t));
        struct batch_queue_job job = {
            .device = device, .queue = queue, .render = render, .prefix = prefix.cmd, .batch = batch.cmd,
            .suffix = suffix.cmd, .bridge = bridge.cmd, .consumer = consumer.cmd, .gate = gate, .finished = finished,
            .completion = completion, .consumed = consumed, .query_copy = query_copy, .epoch = epoch,
        };
        uint64_t signaled = 0;
        if (driver_submit) {
            if (recorded) {
                if (epoch > 1) {
                    check(vkResetCommandPool(device, prefix.pool, 0), "venus-reset-split-pool");
                    if (shared)
                        check(vkResetCommandPool(device, suffix.pool, 0), "venus-reset-second-split-pool");
                }
                record_one_time_batch(&job, shared);
            }
            if (legacy_submit)
                enqueue_legacy_batch(&job, second_signal, grouping);
            else
                enqueue_driver_batches(&job, recorded ? NULL : driver_batches, grouping);
            batch_signal(device, signal_queue, gate, epoch);
            if (legacy_submit) {
                batch_wait(device, completion);
                uint64_t second_value;
                check(vkGetSemaphoreCounterValue(device, finished, &signaled), "venus-legacy-first-timeline");
                check(vkGetSemaphoreCounterValue(device, second_signal, &second_value), "venus-legacy-second-timeline");
                if (signaled != epoch || second_value != epoch * 7)
                    fprintf(stderr, "VENUS_LEGACY_SIGNALS epoch=%llu first=%llu second=%llu\n",
                            (unsigned long long)epoch, (unsigned long long)signaled, (unsigned long long)second_value);
                require(signaled == epoch && second_value == epoch * 7, "venus-legacy-timelines-after-fence");
            } else if (grouping == NO_GROUP) {
                check(vkQueueWaitIdle(queue), "venus-queue-idle-after-enqueue");
            }
        } else {
            require(!pthread_mutex_init(&job.mutex, NULL), "ordered-init-mutex");
            require(!pthread_cond_init(&job.condition, NULL), "ordered-init-condition");
            pthread_t worker;
            require(!pthread_create(&worker, NULL, execute_batch_job, &job), "ordered-enqueue-split");
            require(vkGetFenceStatus(device, completion) == VK_NOT_READY, "ordered-pending-at-submit");
            require(!pthread_mutex_lock(&job.mutex), "ordered-enqueue-lock");
            job.enqueue_consumer = true;
            while (!job.prefix_enqueued)
                require(!pthread_cond_wait(&job.condition, &job.mutex), "ordered-observe-prefix");
            require(!pthread_mutex_unlock(&job.mutex), "ordered-enqueue-unlock");
            batch_signal(device, signal_queue, gate, epoch);

            require(!pthread_mutex_lock(&job.mutex), "ordered-observe-lock");
            while (!job.batches_finished)
                require(!pthread_cond_wait(&job.condition, &job.mutex), "ordered-observe-batches");
            check(vkGetSemaphoreCounterValue(device, finished, &signaled), "ordered-semaphore-value");
            require(signaled == epoch - 1 && vkGetFenceStatus(device, completion) == VK_NOT_READY &&
                    vkGetFenceStatus(device, consumed) == VK_NOT_READY, "ordered-no-premature-publication");
            job.allow_suffix = true;
            require(!pthread_cond_signal(&job.condition), "ordered-allow-suffix");
            require(!pthread_mutex_unlock(&job.mutex), "ordered-observe-unlock");
            require(!pthread_join(worker, NULL), "ordered-join-worker");
            require(!pthread_cond_destroy(&job.condition), "ordered-destroy-condition");
            require(!pthread_mutex_destroy(&job.mutex), "ordered-destroy-mutex");
        }
        batch_wait(device, grouping == NO_GROUP ? consumed : completion);
        check(vkGetFenceStatus(device, completion), "ordered-application-fence");
        check(vkGetSemaphoreCounterValue(device, finished, &signaled), "ordered-application-semaphore");
        require(signaled == epoch, "ordered-final-timeline-value");
        require(!memcmp(render->pixels.data, expected_pixels, IMAGE_BYTES),
                "ordered-cross-batch-pixels");
        const uint64_t *values = observed.data;
        uint64_t samples = 0;
        for (unsigned slot = 0; slot < MAX_BATCHES; slot++) {
            require(values[slot * 2 + 1] != 0, "ordered-gpu-query-availability");
            samples += values[slot * 2];
        }
        const uint32_t *visible = (const void *)((const uint8_t *)observed.data + query_bytes);
        require(visible[0] == 1 && visible[1] == 17 && samples == expected_samples, "ordered-consumer-result");
        printf("VENUS_ORDERED_BATCHES epoch=%llu batches=%u signal=%s queries=%u samples=%llu msaa=%u submit=%s result=pass\n",
               (unsigned long long)epoch, MAX_BATCHES, signal_queue ? "second-queue" : "host",
               MAX_BATCHES, (unsigned long long)samples, render->resolved.image ? 4 : 1,
               shared ? (legacy_submit ? "recorded-legacy-shared" : "recorded-shared") :
               grouping == SEPARATE_BATCHES ? (legacy_submit ? "recorded-legacy-group" : "recorded-group") :
               legacy_submit ? "recorded-legacy" :
               recorded ? "recorded" : (driver_submit ? "submit2" : "explicit"));
    }

    if (recorded)
        vkFreeCommandBuffers(device, prefix.pool, 1, &prefix.cmd);
    else if (driver_submit) {
        for (unsigned slot = 0; slot < MAX_BATCHES; slot++)
            vkDestroyCommandPool(device, driver_batches[slot].pool, NULL);
    }
    if (signal_queue)
        check(vkQueueWaitIdle(signal_queue), "ordered-signal-queue-idle");
    vkDestroyFence(device, consumed, NULL);
    vkDestroyFence(device, completion, NULL);
    vkDestroySemaphore(device, second_signal, NULL);
    vkDestroySemaphore(device, finished, NULL);
    vkDestroySemaphore(device, gate, NULL);
    if (shared)
        vkDestroyCommandPool(device, bridge.pool, NULL);
    vkDestroyCommandPool(device, consumer.pool, NULL);
    vkDestroyCommandPool(device, suffix.pool, NULL);
    vkDestroyCommandPool(device, batch.pool, NULL);
    vkDestroyCommandPool(device, prefix.pool, NULL);
    destroy_buffer(device, observed);
    destroy_buffer(device, query_copy);
}

static bool supports_msaa_target(VkPhysicalDevice physical, VkFormat format, VkImageUsageFlags usage)
{
    VkImageFormatProperties properties;
    return vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &properties) == VK_SUCCESS &&
        (properties.sampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0;
}

static void record_instance_draw(VkCommandBuffer cmd, const struct batch_render *render,
                                 VkBuffer vertices, unsigned count, unsigned index_count, bool indirect)
{
    begin_batch_render(cmd, render, true, false);
    const VkDeviceSize offset = 0;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, render->draw);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &offset);
    vkCmdBindIndexBuffer(cmd, render->index, 0, VK_INDEX_TYPE_UINT16);
    if (indirect)
        vkCmdDrawIndexedIndirect(cmd, render->state.handle, offsetof(struct batch_commands, input), 1, 0);
    else
        vkCmdDrawIndexed(cmd, index_count, count, 1, -1, 11);
    vkCmdEndRendering(cmd);
    finish_batch_color(cmd, render);
}

static void run_runtime_batches(VkPhysicalDevice physical, VkDevice device, VkQueue queue, VkQueue signal_queue,
                                uint32_t family, const struct batch_render *render,
                                const struct batch_render *reference, VkBuffer vertices, bool tessellation)
{
    const struct command_resources draw = command_resources(device, family);
    const struct command_resources expected = command_resources(device, family);
    const struct command_resources consumer = command_resources(device, family);
    const struct buffer marker = create_buffer(physical, device, sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkSemaphoreTypeCreateInfo type = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
    };
    const VkSemaphoreCreateInfo semaphore = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type };
    VkSemaphore gate, finished;
    check(vkCreateSemaphore(device, &semaphore, NULL, &gate), "runtime-gate");
    check(vkCreateSemaphore(device, &semaphore, NULL, &finished), "runtime-finished");
    const VkFence completion = batch_fence(device);
    const VkFence consumed = batch_fence(device);

    begin(consumer.cmd);
    const VkBufferCopy region = { .srcOffset = offsetof(struct batch_commands, available), .size = sizeof(uint32_t) };
    memory_barrier(consumer.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdCopyBuffer(consumer.cmd, render->state.handle, marker.handle, 1, &region);
    memory_barrier(consumer.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    check(vkEndCommandBuffer(consumer.cmd), "runtime-consumer");

    const unsigned index_count = tessellation ? 4 : 2;
    static const unsigned inputs[] = { 0, 1, 5, 6, 17 };
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
        const uint64_t epoch = i + 1;
        const unsigned instances = inputs[i];
        check(vkResetCommandPool(device, expected.pool, 0), "runtime-reference-reset");
        begin(expected.cmd);
        record_instance_draw(expected.cmd, reference, vertices, instances, index_count, false);
        memory_barrier(expected.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        submit(device, queue, expected.cmd);

        *(uint32_t *)marker.data = 0;
        const VkFence fences[] = { completion, consumed };
        check(vkResetFences(device, 2, fences), "runtime-reset-fences");
        check(vkResetCommandPool(device, draw.pool, 0), "runtime-draw-pool-reset");
        const VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        check(vkBeginCommandBuffer(draw.cmd, &info), "runtime-draw-begin");
        emit_seed(draw.cmd, render->generate, render->resources, instances, tessellation ? 4 : 3);
        record_instance_draw(draw.cmd, render, vertices, instances, index_count, true);
        vkCmdFillBuffer(draw.cmd, render->state.handle, region.srcOffset, sizeof(uint32_t), 1);
        memory_barrier(draw.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
        check(vkEndCommandBuffer(draw.cmd), "runtime-draw-end");
        const struct batch_queue_job job = {
            .device = device, .queue = queue, .prefix = draw.cmd, .consumer = consumer.cmd,
            .gate = gate, .finished = finished, .completion = completion, .consumed = consumed, .epoch = epoch,
        };
        enqueue_driver_batches(&job, NULL, NO_GROUP);
        batch_signal(device, signal_queue, gate, epoch);
        batch_wait(device, consumed);
        batch_wait(device, completion);
        uint64_t signaled;
        check(vkGetSemaphoreCounterValue(device, finished, &signaled), "runtime-timeline");
        require(signaled == epoch && *(uint32_t *)marker.data == 1, "runtime-consumer-result");
        require(!memcmp(render->pixels.data, reference->pixels.data, IMAGE_BYTES), "runtime-indirect-pixels");
        unsigned lit_pixels = 0;
        const uint8_t *rgba = render->pixels.data;
        for (unsigned p = 0; p < WIDTH * HEIGHT; p++)
            lit_pixels += rgba[p * 4 + 3] != 0;
        require((lit_pixels != 0) == (instances != 0), "runtime-image-coverage");
        printf("VENUS_RUNTIME_BATCHES instances=%u pixels=%u msaa=%u signal=%s tessellation=%u result=pass\n",
               instances, lit_pixels, render->resolved.image ? 4 : 1, signal_queue ? "second-queue" : "host", tessellation);
    }

    if (signal_queue)
        check(vkQueueWaitIdle(signal_queue), "runtime-gate-idle");
    vkDestroyFence(device, consumed, NULL);
    vkDestroyFence(device, completion, NULL);
    vkDestroySemaphore(device, finished, NULL);
    vkDestroySemaphore(device, gate, NULL);
    vkDestroyCommandPool(device, consumer.pool, NULL);
    vkDestroyCommandPool(device, expected.pool, NULL);
    vkDestroyCommandPool(device, draw.pool, NULL);
    destroy_buffer(device, marker);
}

static void run_batches(VkPhysicalDevice physical, VkDevice device, VkQueue queue, VkQueue signal_queue,
                        uint32_t family, char **module_paths, bool stress, bool ordered, bool msaa, bool driver_submit,
                        bool recorded, bool legacy_submit, enum batch_grouping grouping, bool runtime, bool logical_tessellation)
{
    const unsigned capacity = stress ? 4096 : 5;
    const unsigned largest = stress ? 12288 : 17;
    const struct buffer scratch = create_buffer(physical, device, capacity * 16 * sizeof(float),
                                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const struct buffer state = create_buffer(physical, device, sizeof(struct batch_commands),
                                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const struct buffer reference = create_buffer(physical, device, largest * 16 * sizeof(float),
                                                   VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const struct buffer index = create_buffer(physical, device, largest * 2 * sizeof(uint16_t),
                                               VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    const struct buffer pixels = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer reference_pixels = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkExtent3D extent = { WIDTH, HEIGHT, 1 };
    const VkImageUsageFlags depth_usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    const VkImageAspectFlags depth_aspects = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    VkFormat depth = VK_FORMAT_UNDEFINED;
    struct target batched_depth = { 0 }, expected_depth = { 0 }, batched_resolved = { 0 }, expected_resolved = { 0 };
    const VkSampleCountFlagBits samples = msaa ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
    if (msaa) {
        require(supports_msaa_target(physical, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), "ordered-msaa-color");
        depth = supports_msaa_target(physical, VK_FORMAT_D32_SFLOAT_S8_UINT, depth_usage)
            ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D24_UNORM_S8_UINT;
        require(supports_msaa_target(physical, depth, depth_usage), "ordered-msaa-depth-stencil");
        batched_depth = create_attachment_samples(physical, device, depth, extent, depth_usage, depth_aspects, samples);
        expected_depth = create_attachment_samples(physical, device, depth, extent, depth_usage, depth_aspects, samples);
        batched_resolved = create_target(physical, device, format, extent);
        expected_resolved = create_target(physical, device, format, extent);
    }
    const struct target batched = create_attachment_samples(physical, device, format, extent,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, samples);
    const struct target expected = create_attachment_samples(physical, device, format, extent,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, samples);
    const struct compute_resources resources = compute_resources(device, scratch, state, (struct buffer){ 0 },
                                                                sizeof(struct batch_settings));
    const struct command_resources commands = command_resources(device, family);
    const VkCommandBuffer cmd = commands.cmd;
    const VkShaderModule compute = load_shader(device, module_paths[0]);
    const VkShaderModule vertex = load_shader(device, module_paths[1]);
    const VkShaderModule fragment = load_shader(device, module_paths[2]);
    const VkPipeline generate = compute_pipeline(device, resources.layout, compute);
    const VkShaderModule control = logical_tessellation ? load_shader(device, module_paths[3]) : VK_NULL_HANDLE;
    const VkShaderModule evaluation = logical_tessellation ? load_shader(device, module_paths[4]) : VK_NULL_HANDLE;
    const VkPipeline draw = graphics_pipeline(device, resources.layout, vertex, control, evaluation, fragment,
                                              depth, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                              (logical_tessellation ? 4 : 8) * sizeof(float));
    vkDestroyShaderModule(device, control, NULL);
    vkDestroyShaderModule(device, evaluation, NULL);
    vkDestroyShaderModule(device, compute, NULL);
    vkDestroyShaderModule(device, vertex, NULL);
    vkDestroyShaderModule(device, fragment, NULL);
    const VkSemaphoreTypeCreateInfo type = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
    };
    const VkSemaphoreCreateInfo semaphore_info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type };
    VkSemaphore allow;
    check(vkCreateSemaphore(device, &semaphore_info, NULL, &allow), "allow-semaphore");
    const VkQueryPoolCreateInfo query_info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = MAX_BATCHES + 1,
    };
    VkQueryPool queries;
    check(vkCreateQueryPool(device, &query_info, NULL, &queries), "occlusion-query-pool");
    uint16_t *indices = index.data;
    for (unsigned i = 0; i < largest * 2; i++)
        indices[i] = i;
    float (*vertices)[16] = reference.data;
    for (unsigned i = 0; i < largest; i++) {
        const unsigned id = 11 + i;
        const float color = (float)(id & 255) / 255.0f;
        const float y = (float)(id % 8) * 0.1875f - 0.71875f;
        float z = 0.5f;
        if (msaa && id >= 19)
            z = id >= 27 ? 0.125f : ((id & 1) ? 0.25f : 0.75f);
        const float line[] = { -0.75f, y, z, 1, color, 0.5f, 0.25f, 1, 0.75f, y, z, 1, color, 0.5f, 0.25f, 1 };
        memcpy(vertices[i], line, sizeof(line));
    }
    if (logical_tessellation) {
        const float points[4][4] = {
            { -1.5f, -1.5f, 4 }, { 1.5f, -1.5f, 4 },
            { -1.5f, 1.5f, 4 }, { 1.5f, 1.5f, 128 },
        };
        memcpy(reference.data, points, sizeof(points));
    }
    const struct batch_render batch = {
        .resources = resources, .generate = generate, .draw = draw, .queries = queries, .target = batched,
        .depth_stencil = batched_depth, .resolved = batched_resolved,
        .scratch = scratch, .state = state, .index = index.handle, .pixels = pixels,
        .vertices = vertices, .capacity = capacity,
    };
    const struct batch_render reference_render = {
        .draw = draw, .index = index.handle, .target = expected, .depth_stencil = expected_depth,
        .resolved = expected_resolved, .pixels = reference_pixels,
    };
    if (runtime) {
        run_runtime_batches(physical, device, queue, signal_queue, family, &batch, &reference_render,
                            reference.handle, logical_tessellation);
    } else {
        struct batch_commands *values = state.data;
        const uint32_t small_cases[] = { 5, 6, 17 };
        const uint32_t stress_cases[] = { 12287, 12288 };
        const uint32_t ordered_cases[] = { 17 };
        const uint32_t *instances = ordered ? ordered_cases : stress ? stress_cases : small_cases;
        const unsigned trials = ordered ? 1 : stress ? sizeof(stress_cases) / sizeof(stress_cases[0]) : sizeof(small_cases) / sizeof(small_cases[0]);
        for (unsigned trial = 0; trial < trials; trial++) {
            record_seed(cmd, generate, resources, instances[trial]);
            const uint64_t permit = 1 + trial;
            const VkFence wrote_args = batch_fence(device);
            batch_submit_wait(queue, cmd, allow, permit, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, wrote_args);
            require(vkGetFenceStatus(device, wrote_args) == VK_NOT_READY, "wait-before-signal");
            batch_signal(device, signal_queue, allow, permit);
            batch_wait(device, wrote_args);
            vkDestroyFence(device, wrote_args, NULL);

            const VkDrawIndexedIndirectCommand args = values->input;
            require(args.indexCount == 2 && args.instanceCount == instances[trial] && args.firstInstance == 11 &&
                    values->available == 0 && values->processed == 0, "gpu-generated-input");
            const unsigned batches = draw_batches(device, queue, cmd, &batch, args.instanceCount, true);

            check(vkResetCommandBuffer(cmd, 0), "direct-reset");
            begin(cmd);
            vkCmdResetQueryPool(cmd, queries, MAX_BATCHES, 1);
            begin_batch_render(cmd, &reference_render, true, msaa);
            vkCmdBeginQuery(cmd, queries, MAX_BATCHES, VK_QUERY_CONTROL_PRECISE_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw);
            const VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &reference.handle, &offset);
            vkCmdBindIndexBuffer(cmd, index.handle, 0, VK_INDEX_TYPE_UINT16);
            vkCmdDrawIndexed(cmd, args.instanceCount * 2, 1, 0, 0, 0);
            vkCmdEndQuery(cmd, queries, MAX_BATCHES);
            vkCmdEndRendering(cmd);
            read_color(cmd, msaa ? expected_resolved : expected, reference_pixels.handle);
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            submit(device, queue, cmd);
            require(!memcmp(pixels.data, reference_pixels.data, IMAGE_BYTES), "cross-batch-pixels");
            uint64_t samples[MAX_BATCHES], unsplit;
            check(vkGetQueryPoolResults(device, queries, 0, batches, batches * sizeof(uint64_t), samples,
                                        sizeof(uint64_t), VK_QUERY_RESULT_64_BIT), "split-occlusion-values");
            check(vkGetQueryPoolResults(device, queries, MAX_BATCHES, 1, sizeof(unsplit), &unsplit,
                                        sizeof(unsplit), VK_QUERY_RESULT_64_BIT), "direct-occlusion-value");
            uint64_t total_samples = 0;
            for (unsigned i = 0; i < batches; i++)
                total_samples += samples[i];
            require(unsplit != 0 && total_samples == unsplit, "cross-batch-occlusion");
            VkMemoryRequirements scratch_memory, state_memory;
            vkGetBufferMemoryRequirements(device, scratch.handle, &scratch_memory);
            vkGetBufferMemoryRequirements(device, state.handle, &state_memory);
            printf("VENUS_INDIRECT_BATCHES instances=%u batches=%u scratch=%llu available=%u samples=%llu signal=%s result=pass\n",
                   args.instanceCount, batches, (unsigned long long)(scratch_memory.size + state_memory.size), values->available,
                   (unsigned long long)total_samples, signal_queue ? "second-queue" : "host");
        }
        if (ordered) {
            uint64_t expected_samples = 0;
            check(vkGetQueryPoolResults(device, queries, MAX_BATCHES, 1, sizeof(expected_samples), &expected_samples,
                                        sizeof(expected_samples), VK_QUERY_RESULT_64_BIT), "ordered-reference-samples");
            run_ordered_batches(physical, device, queue, signal_queue, family, &batch, reference_pixels.data,
                                expected_samples, driver_submit, recorded, legacy_submit, grouping);
        }
    }
    if (signal_queue)
        check(vkQueueWaitIdle(signal_queue), "signal-queue-idle");
    vkDestroyQueryPool(device, queries, NULL);
    vkDestroySemaphore(device, allow, NULL);
    vkDestroyCommandPool(device, commands.pool, NULL);
    vkDestroyPipeline(device, draw, NULL);
    vkDestroyPipeline(device, generate, NULL);
    destroy_compute_resources(device, resources);
    destroy_target(device, expected);
    destroy_target(device, batched);
    if (msaa) {
        destroy_target(device, batched_depth);
        destroy_target(device, expected_depth);
        destroy_target(device, batched_resolved);
        destroy_target(device, expected_resolved);
    }
    destroy_buffer(device, reference_pixels);
    destroy_buffer(device, pixels);
    destroy_buffer(device, index);
    destroy_buffer(device, reference);
    destroy_buffer(device, state);
    destroy_buffer(device, scratch);
}

enum {
    TRIANGLE_INSTANCES = 256,
    TRIANGLE_CONTROL_POINTS = 4,
    TRIANGLE_BATCH_PATCHES = 64,
    TRIANGLE_POINTS = 19,
    TRIANGLE_INDICES = 72,
    TRIANGLE_RASTER_START = TRIANGLE_BATCH_PATCHES * (TRIANGLE_CONTROL_POINTS + 9),
    TRIANGLE_DOMAIN_START = TRIANGLE_RASTER_START + TRIANGLE_BATCH_PATCHES * TRIANGLE_POINTS * 2,
};

struct triangle_statistics {
    uint32_t control;
    uint32_t evaluation;
    uint32_t unsupported;
    uint32_t available;
};

static VkPipeline load_compute(VkDevice device, VkPipelineLayout layout, const char *name)
{
    const VkShaderModule module = load_shader(device, name);
    const VkPipeline pipeline = compute_pipeline(device, layout, module);
    vkDestroyShaderModule(device, module, NULL);
    return pipeline;
}

enum {
    LIFECYCLE_QUERY_COUNT = 1024,
    LIFECYCLE_FIRST_QUERY = LIFECYCLE_QUERY_COUNT - 3,
    LIFECYCLE_STATISTICS = 11,
    LIFECYCLE_RESULT_WORDS = LIFECYCLE_STATISTICS + 2,
    LIFECYCLE_XFB_STRIDE = 24,
    LIFECYCLE_XFB_PRIMITIVES = TRIANGLE_INDICES / 3,
    LIFECYCLE_XFB_RECORDS = 1 + 3 * TRIANGLE_INDICES,
};

struct lifecycle_copies {
    uint64_t wide[3][LIFECYCLE_RESULT_WORDS];
    uint32_t narrow[3][LIFECYCLE_RESULT_WORDS];
    uint64_t occlusion[3], stream[4];
};

struct lifecycle_queries {
    VkQueryPool statistics, occlusion, timestamps, stream;
};

struct lifecycle_capture {
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind;
    PFN_vkCmdBeginTransformFeedbackEXT begin;
    PFN_vkCmdEndTransformFeedbackEXT end;
    PFN_vkCmdBeginQueryIndexedEXT begin_query;
    PFN_vkCmdEndQueryIndexedEXT end_query;
    struct buffer data, cursor;
};

static struct lifecycle_capture create_lifecycle_capture(VkPhysicalDevice physical, VkDevice device)
{
    struct lifecycle_capture capture = {
        .bind = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT"),
        .begin = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT"),
        .end = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT"),
        .begin_query = (PFN_vkCmdBeginQueryIndexedEXT)vkGetDeviceProcAddr(device, "vkCmdBeginQueryIndexedEXT"),
        .end_query = (PFN_vkCmdEndQueryIndexedEXT)vkGetDeviceProcAddr(device, "vkCmdEndQueryIndexedEXT"),
    };
    require(capture.bind && capture.begin && capture.end && capture.begin_query && capture.end_query,
            "lifecycle-stream-entry-points");
    capture.data = create_buffer(physical, device, (LIFECYCLE_XFB_RECORDS + 1) * LIFECYCLE_XFB_STRIDE,
                                VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
    capture.cursor = create_buffer(physical, device, 2 * sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
    return capture;
}

static void require_unavailable(VkDevice device, VkQueryPool pool, uint32_t slot, uint32_t counters)
{
    uint64_t values[LIFECYCLE_STATISTICS + 1];
    memset(values, 0xa5, sizeof(values));
    require(vkGetQueryPoolResults(device, pool, slot, 1, sizeof(values), values, sizeof(values),
                                  VK_QUERY_RESULT_64_BIT) == VK_NOT_READY, "lifecycle-unavailable");
    const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | VK_QUERY_RESULT_PARTIAL_BIT;
    const VkResult result = vkGetQueryPoolResults(device, pool, slot, 1, sizeof(values), values, sizeof(values), flags);
    require((result == VK_NOT_READY || result == VK_SUCCESS) && values[counters] == 0,
            "lifecycle-availability-reset");
}

enum { LIFECYCLE_MULTIDRAW_COUNT = 3 };
struct lifecycle_multidraw {
    struct { VkDrawIndexedIndirectCommand draw; uint32_t padding; } indexed[LIFECYCLE_MULTIDRAW_COUNT];
    struct { VkDrawIndirectCommand draw; uint32_t padding; } vertices[LIFECYCLE_MULTIDRAW_COUNT];
};

static void record_query_lifecycle(VkCommandBuffer cmd, struct lifecycle_queries queries, VkPipeline pipeline, struct target color,
                                   VkBuffer input, VkBuffer indices, VkBuffer arguments,
                                   VkBuffer seed, const struct lifecycle_capture *capture, bool stream_outside, bool multi_cut)
{
    const VkQueryPool pool = queries.statistics;
    const VkDeviceSize offset = 0;
    begin(cmd);
    if (seed) {
        const VkBufferCopy copy = { .size = sizeof(struct lifecycle_multidraw) };
        vkCmdCopyBuffer(cmd, seed, arguments, 1, &copy);
        memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    }
    vkCmdResetQueryPool(cmd, pool, LIFECYCLE_FIRST_QUERY, 3);
    vkCmdResetQueryPool(cmd, queries.occlusion, 0, 1);
    vkCmdResetQueryPool(cmd, queries.timestamps, 0, 2);
    if (capture)
        vkCmdResetQueryPool(cmd, queries.stream, 0, 1);
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, queries.timestamps, 0);
    const bool occlusion_outside = capture && !stream_outside;
    if (occlusion_outside)
        vkCmdBeginQuery(cmd, queries.occlusion, 0, VK_QUERY_CONTROL_PRECISE_BIT);
    if (capture && stream_outside)
        capture->begin_query(cmd, queries.stream, 0, 0, 0);
    begin_color(cmd, color, true);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindVertexBuffers(cmd, 0, 1, &input, &offset);
    vkCmdBindIndexBuffer(cmd, indices, 0, VK_INDEX_TYPE_UINT16);
    if (!capture)
        vkCmdBeginQuery(cmd, queries.occlusion, 0, VK_QUERY_CONTROL_PRECISE_BIT);
    if (capture) {
        const VkDeviceSize range = LIFECYCLE_XFB_RECORDS * LIFECYCLE_XFB_STRIDE;
        capture->bind(cmd, 0, 1, &capture->data.handle, &offset, &range);
        capture->begin(cmd, 0, 1, &capture->cursor.handle, &offset);
    }
    vkCmdDrawIndexed(cmd, 8, 1, 0, 0, 0);
    /* This query has no previous drawing at the split. The query started
     * outside rendering already owns the result of the preceding draw. */
    if (capture) {
        if (stream_outside)
            vkCmdBeginQuery(cmd, queries.occlusion, 0, VK_QUERY_CONTROL_PRECISE_BIT);
        else
            capture->begin_query(cmd, queries.stream, 0, 0, 0);
    }
    vkCmdBeginQuery(cmd, pool, LIFECYCLE_FIRST_QUERY, 0);
    if (seed)
        vkCmdDrawIndexedIndirect(cmd, arguments, offsetof(struct lifecycle_multidraw, indexed), LIFECYCLE_MULTIDRAW_COUNT,
                                 sizeof(((struct lifecycle_multidraw *)0)->indexed[0]));
    else
        vkCmdDrawIndexedIndirect(cmd, arguments, offsetof(struct batch_commands, input), 1, 0);
    if (multi_cut) {
        const VkClearAttachment marker = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .clearValue.color.float32 = { 0, 0, 1, 1 },
        };
        const VkClearRect center = {
            .rect = { .offset = { WIDTH / 2, HEIGHT / 2 }, .extent = { 1, 1 } }, .layerCount = 1,
        };
        vkCmdClearAttachments(cmd, 1, &marker, 1, &center);
        if (seed)
            vkCmdDrawIndirect(cmd, arguments, offsetof(struct lifecycle_multidraw, vertices), LIFECYCLE_MULTIDRAW_COUNT,
                              sizeof(((struct lifecycle_multidraw *)0)->vertices[0]));
        else
            vkCmdDrawIndexedIndirect(cmd, arguments, offsetof(struct batch_commands, draw), 1, 0);
    }
    vkCmdEndQuery(cmd, pool, LIFECYCLE_FIRST_QUERY);
    vkCmdDrawIndexed(cmd, 8, 1, 0, 0, 0);
    if (capture) {
        const VkDeviceSize output_offset = sizeof(uint32_t);
        capture->end(cmd, 0, 1, &capture->cursor.handle, &output_offset);
        if (!stream_outside)
            capture->end_query(cmd, queries.stream, 0, 0);
    }
    if (!occlusion_outside)
        vkCmdEndQuery(cmd, queries.occlusion, 0);
    vkCmdEndRendering(cmd);
    if (occlusion_outside)
        vkCmdEndQuery(cmd, queries.occlusion, 0);
    if (capture && stream_outside)
        capture->end_query(cmd, queries.stream, 0, 0);
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, queries.timestamps, 1);
    if (capture)
        memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
            VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    vkCmdBeginQuery(cmd, pool, LIFECYCLE_FIRST_QUERY + 1, 0);
    vkCmdEndQuery(cmd, pool, LIFECYCLE_FIRST_QUERY + 1);
    check(vkEndCommandBuffer(cmd), "lifecycle-record");
}

static void run_triangle_query_lifecycle(VkPhysicalDevice physical, VkDevice device, VkQueue queue,
                                         uint32_t family, VkPipeline pipeline, struct target color,
                                         VkBuffer input, VkBuffer indices, struct buffer args, bool no_wait,
                                         bool stream_output, bool multi_cut, bool multi_indirect)
{
    const struct command_resources producer = command_resources(device, family);
    const struct command_resources consumer = command_resources(device, family);
    const struct buffer result = create_buffer(physical, device, sizeof(struct lifecycle_copies),
                                                VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    struct buffer pixels = { 0 };
    if (multi_cut)
        pixels = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer gpu_arguments = multi_indirect ? create_buffer(physical, device, sizeof(struct lifecycle_multidraw),
        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) : (struct buffer){ 0 };
    const VkBuffer arguments = multi_indirect ? gpu_arguments.handle : args.handle;
    const VkBuffer seed = multi_indirect ? args.handle : VK_NULL_HANDLE;
    const VkQueryPoolCreateInfo query_info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
        .queryCount = LIFECYCLE_QUERY_COUNT, .pipelineStatistics = (1u << LIFECYCLE_STATISTICS) - 1,
    };
    VkQueryPool pool;
    check(vkCreateQueryPool(device, &query_info, NULL, &pool), "lifecycle-query-pool");
    struct lifecycle_queries queries = { .statistics = pool };
    const VkQueryPoolCreateInfo occlusion = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = 1 };
    check(vkCreateQueryPool(device, &occlusion, NULL, &queries.occlusion), "lifecycle-occlusion-pool");
    const VkQueryPoolCreateInfo timestamps = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 };
    check(vkCreateQueryPool(device, &timestamps, NULL, &queries.timestamps), "lifecycle-timestamp-pool");
    struct lifecycle_capture capture;
    if (stream_output) {
        const VkQueryPoolCreateInfo stream_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, .queryCount = 1 };
        check(vkCreateQueryPool(device, &stream_info, NULL, &queries.stream), "lifecycle-stream-pool");
        capture = create_lifecycle_capture(physical, device);
    }
    const struct lifecycle_capture *active_capture = stream_output ? &capture : NULL;
    vkResetQueryPool(device, pool, LIFECYCLE_FIRST_QUERY, 3);

    VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 properties = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    /* The software reference drains its queue inside vkGetQueryPoolResults. */
    const bool poll_while_pending = driver.driverID != VK_DRIVER_ID_MESA_LLVMPIPE;
    const VkQueryResultFlags availability = VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const VkQueryResultFlags wide = VK_QUERY_RESULT_64_BIT | availability;
    const VkQueryResultFlags copy_options = no_wait ? VK_QUERY_RESULT_PARTIAL_BIT : VK_QUERY_RESULT_WAIT_BIT;
    /* Both slots copied on the GPU have a recorded EndQuery. The third slot
     * stays reset for the separate host NOT_READY assertion. */
    const uint32_t copy_count = 2;
    const struct lifecycle_copies *copies = result.data;
    begin(consumer.cmd);
    vkCmdCopyQueryPoolResults(consumer.cmd, pool, LIFECYCLE_FIRST_QUERY, copy_count, result.handle, 0,
                              sizeof(copies->wide[0]), wide | copy_options);
    vkCmdCopyQueryPoolResults(consumer.cmd, pool, LIFECYCLE_FIRST_QUERY, copy_count, result.handle,
                              offsetof(struct lifecycle_copies, narrow), sizeof(copies->narrow[0]), availability | copy_options);
    if (stream_output) {
        vkCmdCopyQueryPoolResults(consumer.cmd, queries.occlusion, 0, 1, result.handle,
                                   offsetof(struct lifecycle_copies, occlusion), sizeof(copies->occlusion), wide | copy_options);
        vkCmdCopyQueryPoolResults(consumer.cmd, queries.stream, 0, 1, result.handle,
                                   offsetof(struct lifecycle_copies, stream), sizeof(copies->stream), wide | copy_options);
    }
    memory_barrier(consumer.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    if (multi_cut) {
        read_color(consumer.cmd, color, pixels.handle);
        memory_barrier(consumer.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    }
    check(vkEndCommandBuffer(consumer.cmd), "lifecycle-consumer");

    const VkSemaphoreTypeCreateInfo type = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
    };
    const VkSemaphoreCreateInfo semaphore = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type };
    VkSemaphore gate, published;
    check(vkCreateSemaphore(device, &semaphore, NULL, &gate), "lifecycle-gate");
    check(vkCreateSemaphore(device, &semaphore, NULL, &published), "lifecycle-timeline");
    const VkFence fences[] = { batch_fence(device), batch_fence(device) };
    const VkCommandBufferSubmitInfo compute[] = {
        { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = producer.cmd },
        { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = consumer.cmd },
    };
    VkSemaphoreSubmitInfo wait = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = gate, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
    VkSemaphoreSubmitInfo signal = wait;
    signal.semaphore = published;
    if (multi_cut) {
        wait.stageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        signal.stageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
    }
    VkSemaphoreSubmitInfo copy_wait = signal;
    copy_wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    if (no_wait)
        copy_wait.stageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    const VkSubmitInfo2 draw = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &wait,
        .commandBufferInfoCount = 1, .pCommandBufferInfos = &compute[0],
        .signalSemaphoreInfoCount = 1, .pSignalSemaphoreInfos = &signal,
    };
    const VkSubmitInfo2 copy = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &copy_wait,
        .commandBufferInfoCount = 1, .pCommandBufferInfos = &compute[1],
    };

    record_query_lifecycle(producer.cmd, queries, pipeline, color, input, indices, arguments, seed, active_capture, false, multi_cut);
    const unsigned instances[] = { 17, 0, 9 };
    const unsigned extra_instances[] = { 1, 0, 3 };
    uint64_t samples_per_draw = 0, samples[3];
    for (unsigned i = 0; i < sizeof(instances) / sizeof(instances[0]); i++) {
        const bool stream_outside = stream_output && i == 2;
        if (i == 2) {
            check(vkResetCommandBuffer(producer.cmd, VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT), "lifecycle-release-recording");
            record_query_lifecycle(producer.cmd, queries, pipeline, color, input, indices,
                                   arguments, seed, active_capture, stream_outside, multi_cut);
        }
        if (i)
            check(vkResetFences(device, 2, fences), "lifecycle-fence-reset");
        vkResetQueryPool(device, pool, LIFECYCLE_FIRST_QUERY, 3);
        require_unavailable(device, pool, LIFECYCLE_FIRST_QUERY, LIFECYCLE_STATISTICS);
        memset(result.data, 0xa5, sizeof(*copies));
        if (stream_output) {
            vkResetQueryPool(device, queries.occlusion, 0, 1);
            vkResetQueryPool(device, queries.stream, 0, 1);
            memset(capture.data.data, 0x5a, (LIFECYCLE_XFB_RECORDS + 1) * LIFECYCLE_XFB_STRIDE);
            uint32_t *cursor = capture.cursor.data;
            cursor[0] = LIFECYCLE_XFB_STRIDE;
            cursor[1] = UINT32_MAX;
        }
        const unsigned extra = multi_cut ? extra_instances[i] : 0;
        const unsigned total = instances[i] + extra;
        if (multi_indirect) {
            const unsigned last_indexed = instances[i] > 1;
            const unsigned last_vertices = extra > 1;
            const struct lifecycle_multidraw commands = {
                .indexed = { { { 8, instances[i] - last_indexed, 0, 0, 0 }, UINT32_MAX },
                             { { 8, 0, 0, 0, 0 }, UINT32_MAX }, { { 8, last_indexed, 0, 0, 3 }, UINT32_MAX } },
                .vertices = { { { 8, extra - last_vertices, 0, 0 }, UINT32_MAX },
                              { { 0, 5, 0, 0 }, UINT32_MAX }, { { 8, last_vertices, 0, 4 }, UINT32_MAX } },
            };
            memcpy(args.data, &commands, sizeof(commands));
        } else {
            struct batch_commands *parameters = args.data;
            parameters->input = (VkDrawIndexedIndirectCommand){ .indexCount = 8, .instanceCount = instances[i] };
            parameters->draw = (VkDrawIndexedIndirectCommand){ .indexCount = 8, .instanceCount = extra };
        }
        wait.value = signal.value = copy_wait.value = i + 1;
        check(vkQueueSubmit2(queue, 1, &draw, fences[0]), "lifecycle-producer-submit");
        check(vkQueueSubmit2(queue, 1, &copy, fences[1]), "lifecycle-consumer-submit");

        uint64_t timeline = 0;
        check(vkGetSemaphoreCounterValue(device, published, &timeline), "lifecycle-timeline-before-gate");
        require(timeline == i && vkGetFenceStatus(device, fences[0]) == VK_NOT_READY, "lifecycle-premature-completion");
        if (poll_while_pending) {
            require_unavailable(device, pool, LIFECYCLE_FIRST_QUERY, LIFECYCLE_STATISTICS);
            if (stream_output) {
                require_unavailable(device, queries.occlusion, 0, 1);
                require_unavailable(device, queries.stream, 0, 2);
            }
        }
        batch_signal(device, VK_NULL_HANDLE, gate, wait.value);

        uint64_t host[2][LIFECYCLE_RESULT_WORDS];
        memset(host, 0xa5, sizeof(host));
        check(vkGetQueryPoolResults(device, pool, LIFECYCLE_FIRST_QUERY, 2, sizeof(host), host, sizeof(host[0]),
                                    wide | VK_QUERY_RESULT_WAIT_BIT), "lifecycle-host-wait");
        batch_wait(device, fences[0]);
        batch_wait(device, fences[1]);
        check(vkGetSemaphoreCounterValue(device, published, &timeline), "lifecycle-timeline-after-copy");
        require(timeline == signal.value, "lifecycle-signal");
        require(host[0][0] == 8 * total && host[0][1] == 2 * total &&
                host[0][8] == 2 * total && host[0][9] == TRIANGLE_POINTS * total, "lifecycle-epoch-counters");
        if (multi_cut) {
            const size_t offset = ((HEIGHT / 2) * WIDTH + WIDTH / 2) * 4;
            const uint8_t blue[] = { 0, 0, 255, 255 };
            require(memcmp((const uint8_t *)pixels.data + offset, blue, sizeof(blue)) == 0,
                    "lifecycle-continuation-marker");
        }
        for (unsigned q = 0; q < 2; q++) {
            require(host[q][LIFECYCLE_STATISTICS] && copies->wide[q][LIFECYCLE_STATISTICS] &&
                    copies->narrow[q][LIFECYCLE_STATISTICS], "lifecycle-ready");
            /* Fields for stages missing from the tessellation pipeline are unspecified. */
            const unsigned observed[] = { 0, 1, 2, 5, 6, 7, 8, 9 };
            for (unsigned index = 0; index < sizeof(observed) / sizeof(observed[0]); index++) {
                const unsigned field = observed[index];
                require(copies->wide[q][field] == host[q][field] &&
                        copies->narrow[q][field] == host[q][field], "lifecycle-gpu-host-agree");
            }
            require(host[q][LIFECYCLE_RESULT_WORDS - 1] == UINT64_C(0xa5a5a5a5a5a5a5a5) &&
                    copies->wide[q][LIFECYCLE_RESULT_WORDS - 1] == UINT64_C(0xa5a5a5a5a5a5a5a5) &&
                    copies->narrow[q][LIFECYCLE_RESULT_WORDS - 1] == UINT32_C(0xa5a5a5a5), "lifecycle-stride");
        }
        require(host[1][0] == 0 && host[1][8] == 0 && host[1][9] == 0, "lifecycle-empty-query");
        require_unavailable(device, pool, LIFECYCLE_FIRST_QUERY + 2, LIFECYCLE_STATISTICS);
        require(copies->wide[2][0] == UINT64_C(0xa5a5a5a5a5a5a5a5) &&
                copies->narrow[2][0] == UINT32_C(0xa5a5a5a5), "lifecycle-copy-count");
        uint64_t occluded[2], elapsed[2][2];
        check(vkGetQueryPoolResults(device, queries.occlusion, 0, 1, sizeof(occluded), occluded, sizeof(occluded), wide),
              "lifecycle-occlusion-results");
        check(vkGetQueryPoolResults(device, queries.timestamps, 0, 2, sizeof(elapsed), elapsed, sizeof(elapsed[0]), wide),
              "lifecycle-timestamp-results");
        require(occluded[1] && elapsed[0][1] && elapsed[1][1], "lifecycle-coexistence-available");
        samples[i] = occluded[0];
        if (instances[i] == 0)
            samples_per_draw = occluded[0] / 2;
        if (stream_output) {
            const unsigned draws = total + 2;
            const unsigned counted_draws = stream_outside ? draws : draws - 1;
            const unsigned fit = draws > 3 ? 3 : draws;
            const unsigned needed = counted_draws * LIFECYCLE_XFB_PRIMITIVES;
            const unsigned written = (stream_outside ? fit : fit - 1) * LIFECYCLE_XFB_PRIMITIVES;
            const unsigned cursor = (1 + fit * TRIANGLE_INDICES) * LIFECYCLE_XFB_STRIDE;
            uint64_t stream[3];
            check(vkGetQueryPoolResults(device, queries.stream, 0, 1, sizeof(stream), stream, sizeof(stream), wide),
                  "lifecycle-stream-results");
            const bool range_matches = stream[0] == written && stream[1] == needed && stream[2] &&
                copies->stream[0] == written && copies->stream[1] == needed && copies->stream[2] &&
                copies->occlusion[0] == samples[i] && copies->occlusion[1] &&
                copies->stream[3] == UINT64_C(0xa5a5a5a5a5a5a5a5) &&
                copies->occlusion[2] == UINT64_C(0xa5a5a5a5a5a5a5a5);
            if (!range_matches) {
                fprintf(stderr, "VENUS_QUERY_RANGE expected epoch=%u wait=%u written=%u needed=%u samples=%llu\n",
                        i + 1, !no_wait, written, needed, (unsigned long long)samples[i]);
                fprintf(stderr, "VENUS_QUERY_RANGE host written=%llu needed=%llu ready=%llu\n",
                        (unsigned long long)stream[0], (unsigned long long)stream[1], (unsigned long long)stream[2]);
                fprintf(stderr, "VENUS_QUERY_RANGE gpu written=%llu needed=%llu ready=%llu guard=%016llx\n",
                        (unsigned long long)copies->stream[0], (unsigned long long)copies->stream[1],
                        (unsigned long long)copies->stream[2], (unsigned long long)copies->stream[3]);
                fprintf(stderr, "VENUS_QUERY_RANGE gpu samples=%llu ready=%llu guard=%016llx\n",
                        (unsigned long long)copies->occlusion[0], (unsigned long long)copies->occlusion[1],
                        (unsigned long long)copies->occlusion[2]);
            }
            require(range_matches, "lifecycle-range-results");
            const uint32_t *positions = capture.cursor.data;
            require(positions[0] == LIFECYCLE_XFB_STRIDE && positions[1] == cursor, "lifecycle-stream-cursor");
            const uint8_t *bytes = capture.data.data;
            for (unsigned byte = 0; byte < (LIFECYCLE_XFB_RECORDS + 1) * LIFECYCLE_XFB_STRIDE; byte++) {
                const unsigned offset = byte % LIFECYCLE_XFB_STRIDE;
                if (byte < LIFECYCLE_XFB_STRIDE || byte >= cursor || offset < 4 || offset >= 20)
                    require(bytes[byte] == 0x5a, "lifecycle-stream-guard");
                else if (offset == 4) {
                    static const uint32_t sentinel[] = { 0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a };
                    require(memcmp(bytes + byte, sentinel, sizeof(sentinel)) != 0, "lifecycle-stream-record");
                }
            }
            printf("VENUS_QUERY_STREAM epoch=%u outside=%u written=%u needed=%u cursor=%u\n",
                   i + 1, stream_outside, written, needed, cursor);
        }
        printf("VENUS_QUERY_LIFECYCLE epoch=%u recording=%s instances=%u tcs=%llu tes=%llu samples=%llu gpu_wait=%u\n",
               i + 1, i == 1 ? "reused" : "new", instances[i],
               (unsigned long long)host[0][8], (unsigned long long)host[0][9], (unsigned long long)samples[i], !no_wait);
    }
    require(samples_per_draw != 0, "lifecycle-reference-samples");
    for (unsigned i = 0; i < sizeof(instances) / sizeof(instances[0]); i++) {
        const unsigned draws = instances[i] + (multi_cut ? extra_instances[i] : 0) +
                               (stream_output && i == 2 ? 1 : 2);
        require(samples[i] == draws * samples_per_draw, "lifecycle-coexisting-occlusion-count");
    }

    check(vkResetCommandBuffer(producer.cmd, 0), "lifecycle-final-reset");
    begin(producer.cmd);
    vkCmdResetQueryPool(producer.cmd, pool, LIFECYCLE_FIRST_QUERY + 1, 1);
    submit(device, queue, producer.cmd);
    require_unavailable(device, pool, LIFECYCLE_FIRST_QUERY + 1, LIFECYCLE_STATISTICS);
    uint64_t remaining[LIFECYCLE_STATISTICS + 1];
    check(vkGetQueryPoolResults(device, pool, LIFECYCLE_FIRST_QUERY, 1, sizeof(remaining), remaining,
                               sizeof(remaining), wide), "lifecycle-neighbor-survives-reset");
    require(remaining[LIFECYCLE_STATISTICS] && remaining[8] == (multi_cut ? 24 : 18), "lifecycle-reset-range");
    printf("VENUS_QUERY_LIFECYCLE PASS pending_host_poll=%u multi_cut=%u multi_indirect=%u\n",
           poll_while_pending, multi_cut, multi_indirect);
    if (multi_cut)
        destroy_buffer(device, pixels);
    if (multi_indirect)
        destroy_buffer(device, gpu_arguments);

    vkDestroyFence(device, fences[1], NULL);
    vkDestroyFence(device, fences[0], NULL);
    vkDestroySemaphore(device, published, NULL);
    vkDestroySemaphore(device, gate, NULL);
    vkDestroyCommandPool(device, consumer.pool, NULL);
    vkDestroyCommandPool(device, producer.pool, NULL);
    vkDestroyQueryPool(device, pool, NULL);
    vkDestroyQueryPool(device, queries.occlusion, NULL);
    vkDestroyQueryPool(device, queries.timestamps, NULL);
    if (stream_output) {
        vkDestroyQueryPool(device, queries.stream, NULL);
        destroy_buffer(device, capture.data);
        destroy_buffer(device, capture.cursor);
    }
    destroy_buffer(device, result);
}

enum { COUNTED_DRAW_MAX = 130, COUNTED_DRAW_EXCESS = 137 };
struct counted_draw_arguments {
    uint32_t guard;
    struct { VkDrawIndexedIndirectCommand draw; uint32_t padding; } indexed[COUNTED_DRAW_MAX];
    struct { VkDrawIndirectCommand draw; uint32_t padding; } vertices[COUNTED_DRAW_MAX];
};

static void run_counted_batches(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family,
                                bool venus, bool occlusion, bool ordinary, bool precise)
{
    static const uint32_t slots[] = { 0, 64, 128, 129 };
    static const float points[][3] = {
        { -1.75f, -1.50f, 4 }, { -0.25f, -1.50f, -7 }, { -1.75f, 1.50f, -7 }, { -0.25f, 1.50f, 41 },
        { 0.25f, -1.50f, 0 }, { 1.75f, -1.50f, -7 }, { 0.25f, 1.50f, -7 }, { 1.75f, 1.50f, 97 },
    };
    static const uint16_t indices[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const VkBufferUsageFlags indirect = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    struct buffer seed = create_buffer(physical, device, sizeof(struct counted_draw_arguments), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    struct buffer arguments = create_buffer(physical, device, sizeof(struct counted_draw_arguments), indirect);
    struct buffer count = create_buffer(physical, device, 2 * sizeof(uint32_t), indirect);
    struct buffer vertices = create_buffer(physical, device, sizeof(points),
                                           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    struct buffer index = create_buffer(physical, device, sizeof(indices),
                                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    struct buffer pixels = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    struct buffer reference = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkDeviceSize statistics_bytes = (LIFECYCLE_STATISTICS + 1) * sizeof(uint64_t);
    struct buffer results = create_buffer(physical, device, statistics_bytes + (ordinary ? 2 * sizeof(uint64_t) : 0),
                                          VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct target target = create_target(physical, device, format, (VkExtent3D){ WIDTH, HEIGHT, 1 });
    const struct target reference_target = create_target(physical, device, format, (VkExtent3D){ WIDTH, HEIGHT, 1 });
    memcpy(vertices.data, points, sizeof(points));
    memcpy(index.data, indices, sizeof(indices));
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "counted-layout");
    const VkShaderModule vs = load_shader(device, ordinary ? "ia-stats-draw-index.vert.spv" : "dxvk.vert.spv");
    const VkShaderModule hs = ordinary ? VK_NULL_HANDLE : load_shader(device, "dxvk.tesc.spv");
    const VkShaderModule ds = ordinary ? VK_NULL_HANDLE : load_shader(device, "dxvk.tese.spv");
    const VkShaderModule fs = load_shader(device, ordinary ? "ia-stats.frag.spv" : "dxvk.frag.spv");
    const VkPipeline pipeline = graphics_pipeline(device, layout, vs, hs, ds, fs, VK_FORMAT_UNDEFINED,
                                                  VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, sizeof(points[0]));
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, ds, NULL);
    vkDestroyShaderModule(device, hs, NULL);
    vkDestroyShaderModule(device, vs, NULL);

    VkQueryPool pool;
    const VkQueryPoolCreateInfo query_info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = occlusion ? VK_QUERY_TYPE_OCCLUSION : VK_QUERY_TYPE_PIPELINE_STATISTICS,
        .queryCount = 2, .pipelineStatistics = occlusion ? 0 : (1u << LIFECYCLE_STATISTICS) - 1,
    };
    check(vkCreateQueryPool(device, &query_info, NULL, &pool), "counted-query-pool");
    VkQueryPool stats = VK_NULL_HANDLE;
    if (ordinary) {
        const VkQueryPoolCreateInfo statistics = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
            .queryCount = 1, .pipelineStatistics = (1u << LIFECYCLE_STATISTICS) - 1,
        };
        check(vkCreateQueryPool(device, &statistics, NULL, &stats), "counted-ordinary-statistics");
    }
    const struct command_resources commands = command_resources(device, family);
    const VkCommandBuffer cmd = commands.cmd;
    const VkDeviceSize count_offset = sizeof(uint32_t);
    const VkDeviceSize queried_bytes = occlusion ? 2 * sizeof(uint64_t) : statistics_bytes;
    const VkQueryControlFlags control = occlusion && precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0;
    const uint32_t draw_vertices = ordinary ? 3 : 4;
    const char *occlusion_report = ordinary ? "VENUS_ORDINARY_COUNT_OCCLUSION" : "VENUS_TESS_COUNT_OCCLUSION";
    const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const VkDeviceSize zero = 0;
    struct counted_draw_arguments *initial = seed.data;
    const struct {
        uint32_t count;
        uint32_t active;
        bool fallback;
    } runs[] = {
        { 0, 0, false }, { 129, 3, false }, { COUNTED_DRAW_EXCESS, 4, false }, { 130, 4, true },
    };
    for (unsigned indexed = 0; indexed < 2; ++indexed) {
        uint64_t prefix_and_suffix = 0;
        for (unsigned run = 0; run < sizeof(runs) / sizeof(runs[0]); ++run) {
            const bool flanking_draws = occlusion && (precise || runs[run].count != 0);
            memset(initial, 0, sizeof(*initial));
            for (unsigned i = 0; i < sizeof(slots) / sizeof(slots[0]); ++i) {
                const uint32_t first = !occlusion && i % 2 ? 4 : 0;
                const bool fallback_slot = runs[run].fallback && i == 3;
                const uint32_t length = !ordinary && fallback_slot ? 5 : draw_vertices;
                /* The ordinary overflow draws more vertices than the private
                 * replay can hold. Its shader clips all but one instance. */
                const uint32_t instances = ordinary && fallback_slot ? 262144 : 1;
                const uint32_t base = ordinary && fallback_slot ? 2 : 0;
                initial->indexed[slots[i]].draw = (VkDrawIndexedIndirectCommand){ length, instances, first, 0, base };
                initial->vertices[slots[i]].draw = (VkDrawIndirectCommand){ length, instances, first, base };
            }
            /* Move the incomplete tessellation patch into the captured vertex span. */
            if (runs[run].fallback && !ordinary) {
                initial->indexed[129].draw.firstIndex = 0;
                initial->vertices[129].draw.firstVertex = 0;
            }
            check(vkResetCommandBuffer(cmd, 0), "counted-reset");
            begin(cmd);
            const VkBufferCopy copy = { .size = sizeof(*initial) };
            vkCmdCopyBuffer(cmd, seed.handle, arguments.handle, 1, &copy);
            vkCmdFillBuffer(cmd, count.handle, count_offset, sizeof(uint32_t), runs[run].count);
            if (ordinary)
                vkCmdFillBuffer(cmd, count.handle, 0, sizeof(uint32_t), 0);
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
            vkCmdResetQueryPool(cmd, pool, 0, 2);
            if (stats)
                vkCmdResetQueryPool(cmd, stats, 0, 1);
            begin_color(cmd, target, true);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.handle, &zero);
            vkCmdBindIndexBuffer(cmd, index.handle, 0, VK_INDEX_TYPE_UINT16);
            vkCmdBeginQuery(cmd, pool, 0, control);
            if (flanking_draws)
                vkCmdDraw(cmd, draw_vertices, 1, 0, 0);
            if (stats)
                vkCmdBeginQuery(cmd, stats, 0, 0);
            const unsigned counted_draws = ordinary && runs[run].count == COUNTED_DRAW_EXCESS ? 2 : 1;
            for (unsigned draw = 0; draw < counted_draws; ++draw) {
                const VkDeviceSize offset = draw ? 0 : count_offset;
                if (indexed)
                    vkCmdDrawIndexedIndirectCount(cmd, arguments.handle, offsetof(struct counted_draw_arguments, indexed),
                                                  count.handle, offset, COUNTED_DRAW_MAX, sizeof(initial->indexed[0]));
                else
                    vkCmdDrawIndirectCount(cmd, arguments.handle, offsetof(struct counted_draw_arguments, vertices),
                                           count.handle, offset, COUNTED_DRAW_MAX, sizeof(initial->vertices[0]));
            }
            if (stats)
                vkCmdEndQuery(cmd, stats, 0);
            if (flanking_draws)
                vkCmdDrawIndexed(cmd, draw_vertices, 1, 0, 0, 0);
            vkCmdEndQuery(cmd, pool, 0);
            vkCmdEndRendering(cmd);
            read_color(cmd, target, pixels.handle);
            vkCmdCopyQueryPoolResults(cmd, pool, 0, 1, results.handle, 0, queried_bytes,
                                      flags | VK_QUERY_RESULT_PARTIAL_BIT);
            if (stats)
                vkCmdCopyQueryPoolResults(cmd, stats, 0, 1, results.handle, queried_bytes, statistics_bytes,
                                          flags | VK_QUERY_RESULT_PARTIAL_BIT);

            begin_color(cmd, reference_target, true);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.handle, &zero);
            vkCmdBindIndexBuffer(cmd, index.handle, 0, VK_INDEX_TYPE_UINT16);
            if (occlusion || !runs[run].fallback)
                vkCmdBeginQuery(cmd, pool, 1, control);
            if (flanking_draws)
                vkCmdDraw(cmd, draw_vertices, 1, 0, 0);
            for (unsigned i = 0; i < runs[run].active; ++i) {
                if (indexed) {
                    const VkDrawIndexedIndirectCommand *draw = &initial->indexed[slots[i]].draw;
                    vkCmdDrawIndexed(cmd, draw->indexCount, draw->instanceCount, draw->firstIndex,
                                     draw->vertexOffset, draw->firstInstance);
                } else {
                    const VkDrawIndirectCommand *draw = &initial->vertices[slots[i]].draw;
                    vkCmdDraw(cmd, draw->vertexCount, draw->instanceCount, draw->firstVertex, draw->firstInstance);
                }
            }
            if (flanking_draws)
                vkCmdDrawIndexed(cmd, draw_vertices, 1, 0, 0, 0);
            if (occlusion || !runs[run].fallback)
                vkCmdEndQuery(cmd, pool, 1);
            vkCmdEndRendering(cmd);
            read_color(cmd, reference_target, reference.handle);
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            submit_commands(device, queue, cmd, true, UINT64_C(30000000000));

            uint64_t answer[LIFECYCLE_STATISTICS + 1];
            const VkResult status = vkGetQueryPoolResults(device, pool, 0, 1, queried_bytes, answer, queried_bytes, flags);
            const uint64_t *copy_results = results.data;
            const bool ready = occlusion || !(venus && runs[run].fallback);
            if (occlusion) {
                uint64_t expected[2];
                check(status, "counted-occlusion-host-results");
                check(vkGetQueryPoolResults(device, pool, 1, 1, sizeof(expected), expected, sizeof(expected), flags),
                      "counted-occlusion-reference-results");
                if ((precise && answer[0] != expected[0]) || !answer[1] || !copy_results[1] || !expected[1])
                    fprintf(stderr, "%s mismatch indexed=%u count=%u samples=%llu,%llu,%llu available=%llu,%llu,%llu\n",
                            occlusion_report, indexed, runs[run].count, (unsigned long long)answer[0], (unsigned long long)copy_results[0],
                            (unsigned long long)expected[0], (unsigned long long)answer[1],
                            (unsigned long long)copy_results[1], (unsigned long long)expected[1]);
                require(answer[1] && copy_results[1] && expected[1], "counted-occlusion-available");
                if (!runs[run].count)
                    prefix_and_suffix = expected[0];
                /* Both adjacent draws and every non-empty Count slot cover
                 * the same samples. The incomplete final patch adds none. */
                if (precise) {
                    require(2 * expected[0] == (2 + runs[run].active) * prefix_and_suffix,
                            "counted-occlusion-reference-scope");
                    require(expected[0] && answer[0] == expected[0] && copy_results[0] == expected[0],
                            "counted-occlusion-precise-samples");
                } else {
                    require(!!expected[0] == flanking_draws && !!answer[0] == !!expected[0] && copy_results[0] == answer[0],
                            "counted-occlusion-visible");
                }
                if (stats) {
                    uint64_t statistics[LIFECYCLE_STATISTICS + 1] = { 0 };
                    const uint64_t *copied = copy_results + queried_bytes / sizeof(uint64_t);
                    const VkResult status = vkGetQueryPoolResults(device, stats, 0, 1, statistics_bytes,
                                                                   statistics, statistics_bytes, flags);
                    if (venus && runs[run].fallback) {
                        require(status == VK_NOT_READY && !statistics[LIFECYCLE_STATISTICS] &&
                                !copied[LIFECYCLE_STATISTICS], "counted-ordinary-fallback-statistics");
                    } else {
                        check(status, "counted-ordinary-statistics");
                        require(!memcmp(statistics, copied, statistics_bytes) && statistics[LIFECYCLE_STATISTICS] &&
                                !statistics[3] && !statistics[4] && !statistics[8] && !statistics[9] && !statistics[10],
                                "counted-ordinary-statistics-copy");
                        if (!runs[run].fallback)
                            require(statistics[0] == 3 * runs[run].active && statistics[1] == runs[run].active &&
                                    statistics[2] == statistics[0] && statistics[5] == statistics[1] &&
                                    (!!statistics[6] == !!runs[run].active) && (!!statistics[7] == !!runs[run].active),
                                    "counted-ordinary-statistics-values");
                    }
                }
            } else if (ready) {
                check(status, "counted-host-results");
                require(answer[LIFECYCLE_STATISTICS] && copy_results[LIFECYCLE_STATISTICS], "counted-available");
                for (unsigned field = 0; field < LIFECYCLE_STATISTICS; ++field)
                    require(answer[field] == copy_results[field], "counted-host-gpu-agreement");
                require(answer[3] == 0 && answer[4] == 0 && answer[10] == 0, "counted-inactive-stages");
                require(answer[8] == runs[run].active, "counted-tessellation-control-count");
                require(answer[9] > 0 || !runs[run].active, "counted-tessellation-evaluation-count");
                if (!runs[run].fallback) {
                    uint64_t expected[LIFECYCLE_STATISTICS + 1];
                    check(vkGetQueryPoolResults(device, pool, 1, 1, queried_bytes, expected, queried_bytes, flags),
                          "counted-reference-results");
                    for (unsigned field = 0; field < LIFECYCLE_STATISTICS; ++field)
                        require(answer[field] == expected[field], "counted-reference-counters");
                }
            } else {
                require(status == VK_NOT_READY && !answer[LIFECYCLE_STATISTICS] &&
                        !copy_results[LIFECYCLE_STATISTICS], "counted-fallback-not-available");
            }
            unsigned covered = 0, reference_covered = 0, mismatched = 0;
            const uint8_t *image = pixels.data;
            const uint8_t *reference_image = reference.data;
            for (unsigned i = 0; i < IMAGE_BYTES; i += sizeof(uint32_t)) {
                covered += image[i + 3] != 0;
                reference_covered += reference_image[i + 3] != 0;
                mismatched += memcmp(image + i, reference_image + i, sizeof(uint32_t)) != 0;
            }
            const bool expect_pixels = flanking_draws || runs[run].active != 0;
            if (mismatched || (covered != 0) != expect_pixels)
                fprintf(stderr, "VENUS_TESS_COUNT_PIXELS indexed=%u count=%u covered=%u reference=%u mismatched=%u\n",
                        indexed, runs[run].count, covered, reference_covered, mismatched);
            require((covered != 0) == expect_pixels && !mismatched, "counted-pixels");
            if (occlusion)
                printf("%s indexed=%u count=%u max=%u draws=%u fallback=%u available=%u samples=%llu pixels=%u\n",
                       occlusion_report, indexed, runs[run].count, COUNTED_DRAW_MAX, runs[run].active, runs[run].fallback, ready,
                       (unsigned long long)answer[0], covered);
            else
                printf("VENUS_TESS_COUNT indexed=%u count=%u max=%u draws=%u fallback=%u available=%u tcs=%llu tes=%llu pixels=%u\n",
                       indexed, runs[run].count, COUNTED_DRAW_MAX, runs[run].active, runs[run].fallback, ready,
                       (unsigned long long)(ready ? answer[8] : 0), (unsigned long long)(ready ? answer[9] : 0), covered);
        }
    }
    if (occlusion)
        printf("%s PASS precise=%u\n", occlusion_report, precise);
    else
        puts("VENUS_TESS_COUNT PASS");
    vkDestroyCommandPool(device, commands.pool, NULL);
    vkDestroyQueryPool(device, stats, NULL);
    vkDestroyQueryPool(device, pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    destroy_target(device, reference_target);
    destroy_target(device, target);
    const struct buffer buffers[] = { seed, arguments, count, vertices, index, pixels, reference, results };
    for (unsigned i = 0; i < sizeof(buffers) / sizeof(buffers[0]); ++i)
        destroy_buffer(device, buffers[i]);
}

static void run_triangle_execution(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family,
                                   bool lifecycle, bool no_wait, bool stream_output, bool multi_cut, bool multi_indirect)
{
    const float points[8][4] = {
        { -1.75f, -1.50f, 4 }, { -0.25f, -1.50f, -7 }, { -1.75f, 1.50f, -7 }, { -0.25f, 1.50f, 41 },
        { 0.25f, -1.50f, 0 }, { 1.75f, -1.50f, -7 }, { 0.25f, 1.50f, -7 }, { 1.75f, 1.50f, 97 },
    };
    const uint16_t input_indices[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const unsigned stride = 3 * sizeof(float);
    const struct buffer input = create_buffer(physical, device, 8 * stride,
                                               VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const struct buffer padded_input = create_buffer(physical, device, sizeof(points), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const struct buffer input_index = create_buffer(physical, device, sizeof(input_indices),
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    for (unsigned i = 0; i < 8; i++)
        memcpy((char *)input.data + i * stride, points[i], stride);
    memcpy(padded_input.data, points, sizeof(points));
    memcpy(input_index.data, input_indices, sizeof(input_indices));

    const struct buffer data = create_buffer(physical, device, (TRIANGLE_DOMAIN_START + TRIANGLE_POINTS) * sizeof(float[4]),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer raster_index = create_buffer(physical, device, TRIANGLE_INDICES * sizeof(uint32_t),
                                                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    FILE *table = fopen("triangle-domain.bin", "rb");
    require(table != NULL, "triangle-domain-table");
    require(fread((float (*)[4])data.data + TRIANGLE_DOMAIN_START, sizeof(float[4]), TRIANGLE_POINTS, table) == TRIANGLE_POINTS &&
            fread(raster_index.data, sizeof(uint32_t), TRIANGLE_INDICES, table) == TRIANGLE_INDICES &&
            fgetc(table) == EOF && !ferror(table), "triangle-domain-table-size");
    fclose(table);

    const VkDeviceSize args_size = multi_indirect ? sizeof(struct lifecycle_multidraw) : sizeof(struct batch_commands);
    const struct buffer args = create_buffer(physical, device, args_size,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const struct buffer counters = create_buffer(physical, device,
        sizeof(struct triangle_statistics) + TRIANGLE_BATCH_PATCHES * sizeof(VkDrawIndexedIndirectCommand),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer query = create_buffer(physical, device, sizeof(struct triangle_statistics),
                                               VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct compute_resources seed = compute_resources(device, data, args, (struct buffer){ 0 }, sizeof(struct batch_settings));
    const struct compute_resources compute = compute_resources(device, data, counters, (struct buffer){ 0 }, 0);
    const VkPipeline generate = load_compute(device, seed.layout, "../batches.comp.spv");
    const VkPipeline control = load_compute(device, compute.layout, "tesc.comp.spv");
    const VkPipeline evaluation = load_compute(device, compute.layout, "tese.comp.spv");
    const VkShaderModule vs = load_shader(device, "dxvk.vert.spv");
    const VkShaderModule hs = load_shader(device, "dxvk.tesc.spv");
    const VkShaderModule ds = load_shader(device, stream_output ? "dxvk.tese.xfb.spv" : "dxvk.tese.spv");
    const VkShaderModule fs = load_shader(device, "dxvk.frag.spv");
    const VkShaderModule replay_vs = load_shader(device, "../replay.vert.spv");
    const VkPipeline native = graphics_pipeline(device, compute.layout, vs, hs, ds, fs,
                                                 VK_FORMAT_UNDEFINED, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, stride);
    const VkPipeline raster = graphics_pipeline(device, compute.layout, replay_vs, VK_NULL_HANDLE, VK_NULL_HANDLE, fs,
                                                 VK_FORMAT_UNDEFINED, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 8 * sizeof(float));
    vkDestroyShaderModule(device, replay_vs, NULL);
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, ds, NULL);
    vkDestroyShaderModule(device, hs, NULL);
    vkDestroyShaderModule(device, vs, NULL);

    const VkExtent3D extent = { WIDTH, HEIGHT, 1 };
    const struct target reference = create_target(physical, device, format, extent);
    const struct target replay = create_target(physical, device, format, extent);
    const struct buffer reference_pixels = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer replay_pixels = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct command_resources commands = command_resources(device, family);
    const VkCommandBuffer cmd = commands.cmd;

    if (lifecycle) {
        run_triangle_query_lifecycle(physical, device, queue, family, native, reference,
                                     input.handle, input_index.handle, args, no_wait, stream_output, multi_cut, multi_indirect);
        goto out;
    }

    const VkCommandBufferBeginInfo one_time = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    check(vkBeginCommandBuffer(cmd, &one_time), "triangle-begin");
    emit_seed(cmd, generate, seed, TRIANGLE_INSTANCES, 5);
    begin_color(cmd, reference, true);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, native);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &input.handle, &offset);
    vkCmdBindIndexBuffer(cmd, input_index.handle, 0, VK_INDEX_TYPE_UINT16);
    vkCmdDrawIndexedIndirect(cmd, args.handle, offsetof(struct batch_commands, input), 1, 0);
    vkCmdEndRendering(cmd);
    read_color(cmd, reference, reference_pixels.handle);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    check(vkEndCommandBuffer(cmd), "triangle-end");
    const VkCommandBufferSubmitInfo command = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd,
    };
    const VkSubmitInfo2 first = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &command,
    };
    const VkFence done = batch_fence(device);
    check(vkQueueSubmit2(queue, 1, &first, done), "triangle-submit");
    check(vkWaitForFences(device, 1, &done, VK_TRUE, UINT64_C(10000000000)), "triangle-wait");
    vkDestroyFence(device, done, NULL);

    const VkDrawIndexedIndirectCommand draw = ((const struct batch_commands *)args.data)->input;
    require(draw.indexCount == 8 && draw.instanceCount == TRIANGLE_INSTANCES &&
            !draw.firstIndex && !draw.vertexOffset && !draw.firstInstance, "triangle-gpu-arguments");
    const unsigned patches = draw.indexCount / TRIANGLE_CONTROL_POINTS * draw.instanceCount;
    unsigned batches = 0;
    check(vkResetCommandBuffer(cmd, 0), "triangle-reset");
    begin(cmd);
    vkCmdFillBuffer(cmd, counters.handle, 0, sizeof(struct triangle_statistics), 0);
    const VkDeviceSize raster_offset = TRIANGLE_RASTER_START * sizeof(float[4]);
    for (unsigned first = 0; first < patches; first += TRIANGLE_BATCH_PATCHES) {
        const unsigned remaining = patches - first;
        const unsigned count = remaining < TRIANGLE_BATCH_PATCHES ? remaining : TRIANGLE_BATCH_PATCHES;
        VkBufferCopy copies[TRIANGLE_BATCH_PATCHES / 2];
        for (unsigned i = 0; i < count / 2; i++)
            copies[i] = (VkBufferCopy){ .dstOffset = i * sizeof(points), .size = sizeof(points) };
        vkCmdCopyBuffer(cmd, padded_input.handle, data.handle, count / 2, copies);
        memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute.layout, 0, 1, &compute.set, 0, NULL);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, control);
        vkCmdDispatch(cmd, count, 1, 1);
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, evaluation);
        vkCmdDispatch(cmd, count, 1, 1);
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                       VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);

        begin_color(cmd, replay, first == 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, raster);
        vkCmdBindVertexBuffers(cmd, 0, 1, &data.handle, &raster_offset);
        vkCmdBindIndexBuffer(cmd, raster_index.handle, 0, VK_INDEX_TYPE_UINT32);
        for (unsigned i = 0; i < count; i++)
            vkCmdDrawIndexedIndirect(cmd, counters.handle,
                sizeof(struct triangle_statistics) + i * sizeof(VkDrawIndexedIndirectCommand), 1, 0);
        vkCmdEndRendering(cmd);
        memory_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        batches++;
    }
    read_color(cmd, replay, replay_pixels.handle);
    memory_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdFillBuffer(cmd, counters.handle, offsetof(struct triangle_statistics, available), sizeof(uint32_t), 1);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    const VkBufferCopy result_copy = { .size = sizeof(struct triangle_statistics) };
    vkCmdCopyBuffer(cmd, counters.handle, query.handle, 1, &result_copy);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    submit(device, queue, cmd);

    const struct triangle_statistics result = *(const struct triangle_statistics *)query.data;
    unsigned pixels = 0, differences = 0;
    for (unsigned i = 0; i < IMAGE_BYTES; i += 4) {
        pixels += ((const uint8_t *)replay_pixels.data)[i + 3] != 0;
        differences += memcmp((const uint8_t *)replay_pixels.data + i, (const uint8_t *)reference_pixels.data + i, 4) != 0;
    }
    VkMemoryRequirements scratch_requirements, counters_requirements;
    vkGetBufferMemoryRequirements(device, data.handle, &scratch_requirements);
    vkGetBufferMemoryRequirements(device, counters.handle, &counters_requirements);
    printf("VENUS_TRIANGLE_256 instances=%u batches=%u scratch=%llu tcs=%u tes=%u unsupported=%u available=%u pixels=%u differences=%u\n",
           draw.instanceCount, batches, (unsigned long long)(scratch_requirements.size + counters_requirements.size),
           result.control, result.evaluation, result.unsupported, result.available, pixels, differences);
    require(batches == 8 && result.control == patches && result.evaluation == draw.instanceCount * TRIANGLE_POINTS &&
            !result.unsupported && result.available == 1 && pixels && !differences, "triangle-controlled-result");

out:
    vkDestroyCommandPool(device, commands.pool, NULL);
    vkDestroyPipeline(device, raster, NULL);
    vkDestroyPipeline(device, native, NULL);
    vkDestroyPipeline(device, evaluation, NULL);
    vkDestroyPipeline(device, control, NULL);
    vkDestroyPipeline(device, generate, NULL);
    destroy_compute_resources(device, compute);
    destroy_compute_resources(device, seed);
    destroy_target(device, replay);
    destroy_target(device, reference);
    const struct buffer buffers[] = {
        input, padded_input, input_index, data, raster_index, args, counters, query, reference_pixels, replay_pixels,
    };
    for (unsigned i = 0; i < sizeof(buffers) / sizeof(buffers[0]); i++)
        destroy_buffer(device, buffers[i]);
}

enum { CAPTURE_STRIDE = 24, CAPTURE_PREFIX = 1, CAPTURE_LIMIT = 101, CAPTURE_RECORDS = 103 };

struct runtime_capture {
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind;
    PFN_vkCmdBeginTransformFeedbackEXT begin;
    PFN_vkCmdEndTransformFeedbackEXT end;
    struct buffer data[2], next[2];
    VkQueryPool queries;
};

static struct runtime_capture create_runtime_capture(VkPhysicalDevice physical, VkDevice device)
{
    struct runtime_capture capture = {
        .bind = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT"),
        .begin = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT"),
        .end = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT"),
    };
    require(capture.bind && capture.begin && capture.end, "runtime-capture-entry-points");
    const VkQueryPoolCreateInfo query = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, .queryCount = 2 };
    check(vkCreateQueryPool(device, &query, NULL, &capture.queries), "runtime-capture-query-pool");
    for (unsigned i = 0; i < 2; i++) {
        capture.data[i] = create_buffer(physical, device, CAPTURE_RECORDS * CAPTURE_STRIDE,
            VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
        capture.next[i] = create_buffer(physical, device, sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
        memset(capture.data[i].data, 0x5a, CAPTURE_RECORDS * CAPTURE_STRIDE);
        *(uint32_t *)capture.next[i].data = CAPTURE_PREFIX * CAPTURE_STRIDE;
    }
    return capture;
}

static void begin_runtime_capture(VkCommandBuffer cmd, const struct runtime_capture *capture, uint32_t index)
{
    const VkDeviceSize zero = 0, size = CAPTURE_LIMIT * CAPTURE_STRIDE;
    vkCmdBeginQuery(cmd, capture->queries, index, 0);
    capture->bind(cmd, 0, 1, &capture->data[index].handle, &zero, &size);
    capture->begin(cmd, 0, 1, &capture->next[index].handle, &zero);
}

static void end_runtime_capture(VkCommandBuffer cmd, const struct runtime_capture *capture, uint32_t index)
{
    const VkDeviceSize zero = 0;
    capture->end(cmd, 0, 1, &capture->next[index].handle, &zero);
    vkCmdEndQuery(cmd, capture->queries, index);
}

static void check_runtime_capture(VkDevice device, const struct runtime_capture *capture, unsigned batch, bool geometry)
{
    uint64_t counters[2][3];
    check(vkGetQueryPoolResults(device, capture->queries, 0, 2, sizeof(counters), counters, sizeof(counters[0]),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT), "runtime-capture-query-result");
    const unsigned needed = geometry ? 64 : 32;
    const unsigned records_per_primitive = geometry ? 1 : 2;
    const unsigned base = batch ? CAPTURE_PREFIX + needed * records_per_primitive : CAPTURE_PREFIX;
    const unsigned available = (CAPTURE_LIMIT - base) / records_per_primitive;
    const unsigned written = needed < available ? needed : available;
    const unsigned cursor = (base + written * records_per_primitive) * CAPTURE_STRIDE;
    for (unsigned i = 0; i < 2; i++)
        require(counters[i][0] == written && counters[i][1] == needed && counters[i][2] &&
                *(const uint32_t *)capture->next[i].data == cursor, "runtime-capture-count-and-cursor");
    const uint8_t *bytes = capture->data[1].data;
    const uint8_t *reference = capture->data[0].data;
    for (unsigned i = 0; i < CAPTURE_RECORDS * CAPTURE_STRIDE; i++) {
        /* Some native implementations number the generated input primitives.
         * Check the replay's patch ID separately against Vulkan's TES rule. */
        if (!geometry || i < CAPTURE_PREFIX * CAPTURE_STRIDE || i >= cursor ||
            i % CAPTURE_STRIDE < 4 || i % CAPTURE_STRIDE >= 8)
            require(bytes[i] == reference[i], "runtime-capture-bytes");
        if (i < CAPTURE_PREFIX * CAPTURE_STRIDE || i >= cursor || i % CAPTURE_STRIDE < 4 || i % CAPTURE_STRIDE >= 20)
            require(bytes[i] == 0x5a, "runtime-capture-padding");
    }
    unsigned reference_id_differences = 0;
    if (geometry) {
        for (unsigned i = 0; i < written; i++) {
            uint32_t record[4], reference_id;
            const unsigned offset = (base + i) * CAPTURE_STRIDE + 4;
            memcpy(record, bytes + offset, sizeof(record));
            memcpy(&reference_id, reference + offset, sizeof(reference_id));
            require(record[0] == i / 32 && record[1] == i % 2, "runtime-capture-geometry-ids");
            reference_id_differences += reference_id != record[0];
        }
    }
    printf("VENUS_TESSELLATION_CAPTURE batch=%u written=%u needed=%u cursor=%u geometry=%d reference_id_differences=%u\n",
           batch, written, needed, cursor, geometry, reference_id_differences);
}

enum { VISIBLE_CAPTURE_CAPACITY = 32 };

struct visible_geometry_capture {
    struct buffer positions, counters;
    struct compute_resources reduction;
    VkPipeline pipeline;
};

static struct visible_geometry_capture create_visible_geometry_capture(VkPhysicalDevice physical, VkDevice device)
{
    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    const VkDescriptorPoolSize sizes = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
    struct visible_geometry_capture capture = {
        .positions = create_buffer(physical, device, 2 * sizeof(uint64_t) + VISIBLE_CAPTURE_CAPACITY * 2 * sizeof(float[4]),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_DST_BIT),
        .counters = create_buffer(physical, device, 3 * sizeof(uint32_t),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
            VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT),
        .reduction = allocate_shader_resources(device, bindings, 2, &sizes, 1, sizeof(struct vn_clipping_statistics_push)),
    };
    capture.pipeline = load_compute(device, capture.reduction.layout, "clipping.comp.spv");
    const VkDescriptorBufferInfo buffers[] = {
        { capture.positions.handle, 0, VK_WHOLE_SIZE }, { capture.counters.handle, 0, VK_WHOLE_SIZE },
    };
    VkWriteDescriptorSet writes[2];
    for (uint32_t i = 0; i < 2; i++) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = capture.reduction.set, .dstBinding = i,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i],
        };
    }
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
    return capture;
}

static void reduce_visible_geometry(VkCommandBuffer cmd, VkQueryPool query, const struct visible_geometry_capture *capture)
{
    const uint32_t initial[] = { 0, 0, 1 };
    vkCmdCopyQueryPoolResults(cmd, query, 0, 1, capture->positions.handle, 0, 2 * sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    vkCmdUpdateBuffer(cmd, capture->counters.handle, 0, sizeof(initial), initial);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, capture->pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, capture->reduction.layout, 0, 1,
        &capture->reduction.set, 0, NULL);
    const struct vn_clipping_statistics_push clip = {
        .count_word = 0, .availability_word = 2, .primitive_capacity = VISIBLE_CAPTURE_CAPACITY,
        .vertices_per_primitive = 2, .flags = VN_CLIPPING_DEPTH,
    };
    vkCmdPushConstants(cmd, capture->reduction.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(clip), &clip);
    vkCmdDispatch(cmd, 1, 1, 1);
    memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
}

static void native_input_draw(VkCommandBuffer cmd, bool indexed, uint32_t count, uint32_t instances,
                              uint32_t first_vertex, uint32_t first_instance)
{
    if (indexed)
        vkCmdDrawIndexed(cmd, count, instances, 1, -2, first_instance);
    else
        vkCmdDraw(cmd, count, instances, first_vertex, first_instance);
}

static void record_native_input_capture(VkDevice device, VkCommandBuffer cmd, VkPipeline pipeline,
                                       VkBuffer buffer, VkDeviceSize bytes, bool indexed, uint32_t draws)
{
    const PFN_vkCmdBindTransformFeedbackBuffersEXT bind = (PFN_vkCmdBindTransformFeedbackBuffersEXT)
        vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT");
    const PFN_vkCmdBeginTransformFeedbackEXT begin = (PFN_vkCmdBeginTransformFeedbackEXT)
        vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT");
    const PFN_vkCmdEndTransformFeedbackEXT end = (PFN_vkCmdEndTransformFeedbackEXT)
        vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT");
    require(bind && begin && end, "native-input-capture-commands");
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { .extent = { 1, 1 } }, .layerCount = 1,
    };
    const VkDeviceSize offset = VN_TESS_CAPTURE_WORD * sizeof(uint32_t);
    const VkDeviceSize size = bytes / draws;
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    for (uint32_t i = 0; i < draws; i++) {
        const VkDeviceSize target = offset + size * i;
        const VkDeviceSize command = offset + bytes + i * sizeof(union vn_tess_draw_arguments);
        bind(cmd, 0, 1, &buffer, &target, &size);
        begin(cmd, 0, 0, NULL, NULL);
        if (indexed)
            vkCmdDrawIndexedIndirect(cmd, buffer, command, 1, 0);
        else
            vkCmdDrawIndirect(cmd, buffer, command, 1, 0);
        end(cmd, 0, 0, NULL, NULL);
    }
    vkCmdEndRendering(cmd);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT);
}

static void run_runtime_resources(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family,
                                  bool with_capture, bool geometry_stream, bool visible_geometry,
                                  uint32_t patch_control_points, bool padded_input, bool native_input,
                                  int32_t instance_divisor)
{
    const bool geometry = geometry_stream || visible_geometry;
    const bool variable_patch = patch_control_points != VN_TESS_FIXTURE_CONTROL_POINTS;
    static const float points[2 * VN_TESS_FIXTURE_CONTROL_POINTS][4] = {
        { -1.75f, -1.50f, 4 }, { -0.25f, -1.50f, -7 }, { -1.75f, 1.50f, -7 }, { -0.25f, 1.50f, 41 },
        { 0.25f, -1.50f, 4 }, { 1.75f, -1.50f, -7 }, { 0.25f, 1.50f, -7 }, { 1.75f, 1.50f, 97 },
    };
    const VkDeviceSize vector_bytes = (VN_TESS_RASTER_START + VN_TESS_RASTER_SLOTS) * sizeof(float[4]);
    const VkDeviceSize state_bytes =
        (VN_TESS_STATE_INDICES + VN_TESS_MAX_PATCHES * VN_TESS_MAX_DOMAIN_INDICES) * sizeof(uint32_t);
    const struct buffer data = create_buffer(physical, device, vector_bytes,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const unsigned vertex_stride = variable_patch ? 3 * sizeof(float) : sizeof(points[0]);
    const uint32_t vertex_count = 2 * patch_control_points;
    const bool instance_input = instance_divisor >= 0;
    const uint32_t instances = instance_input ? 4 : 1;
    const uint32_t patch_count = 2 * instances;
    const uint32_t first_instance = instance_input ? 5 : native_input ? 4 : 0;
    const uint32_t capture_draws = instance_divisor == 1 ? 2 : 1;
    const uint32_t first_vertex = padded_input || native_input ? 1 : 0;
    if (instance_input) {
        VkDrawIndexedIndirectCommand draw = {
            .indexCount = vertex_count, .instanceCount = VN_TESS_MAX_PATCHES / 2, .firstInstance = first_instance,
        };
        const bool single_batch = instance_divisor != 1;
        require(vn_tess_replay_fits_batch(&draw, patch_control_points, VN_TESS_MAX_PATCHES, single_batch),
                "exact-instance-batch-limit");
        draw.instanceCount++;
        require(vn_tess_replay_fits_batch(&draw, patch_control_points, VN_TESS_MAX_PATCHES, single_batch) == !single_batch,
                "instance-batch-overflow-policy");
        draw.instanceCount = UINT32_MAX;
        require(vn_tess_replay_fits_batch(&draw, patch_control_points, VN_TESS_MAX_PATCHES, single_batch) == !single_batch,
                "instance-batch-overflow-arithmetic");
    }
    VkDeviceSize bound_vertex_bytes = vertex_count * vertex_stride;
    if (padded_input)
        bound_vertex_bytes = (first_vertex + vertex_count - 1) * PADDED_STRIDE + PADDED_ATTRIBUTE + vertex_stride;
    if (native_input)
        bound_vertex_bytes = (first_vertex + vertex_count) * NATIVE_VERTEX_STRIDE;
    /* The variable patch probe also qualifies for Venus's ordered draw path. */
    const struct buffer vertices = variable_patch ?
        create_buffer(physical, device, bound_vertex_bytes + (padded_input || native_input ? PADDED_BASE : 0),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT) : data;
    const uint32_t value_count = instance_input ? first_instance + instances : first_vertex + vertex_count;
    const VkDeviceSize value_bytes = value_count * NATIVE_VALUE_STRIDE;
    const uint32_t indices[] = { 0, 0, 3, 4, 5, 6, 7, 8 };
    const struct buffer values = native_input ? create_buffer(physical, device, PADDED_BASE + value_bytes,
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) : (struct buffer){ 0 };
    const struct buffer input_index = native_input ? create_buffer(physical, device, sizeof(indices),
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT) : (struct buffer){ 0 };
    if (native_input) {
        memcpy(input_index.data, indices, sizeof(indices));
        for (uint32_t i = 0; i < value_count; i++) {
            const uint16_t value = 17 + i * 13;
            memcpy((uint8_t *)values.data + PADDED_BASE + i * NATIVE_VALUE_STRIDE, &value, sizeof(value));
        }
    }
    const struct buffer state = create_buffer(physical, device, state_bytes,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    const size_t arguments_offset = offsetof(struct vn_tess_indirect, batch);
    const size_t arguments_bytes = offsetof(struct vn_tess_indirect, fallback) - arguments_offset;
    const VkDeviceSize capture_bytes = native_input ? vertex_count * instances * NATIVE_CAPTURE_WORDS * sizeof(uint32_t) : 0;
    const VkDeviceSize command_bytes = native_input ? capture_draws * sizeof(union vn_tess_draw_arguments) : 0;
    const struct buffer arguments = create_buffer(physical, device, arguments_bytes + capture_bytes + command_bytes,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | (native_input ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : 0));
    const struct buffer uniforms[] = {
        create_buffer(physical, device, sizeof(float[4]), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT),
        create_buffer(physical, device, sizeof(float[4]), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT),
    };
    struct vn_tess_indirect packet = {
        .batch = { .indexCount = vertex_count, .instanceCount = instances, .firstInstance = first_instance },
    };
    float (*input)[4] = data.data;
    for (uint32_t patch = 0; patch < 2; patch++) {
        for (uint32_t i = 0; i < patch_control_points; i++) {
            const uint32_t index = patch * patch_control_points + i;
            const float *point = points[patch * VN_TESS_FIXTURE_CONTROL_POINTS + i];
            memcpy(input[index], point, sizeof(points[0]));
            if (native_input) {
                const uint32_t record = first_vertex + index;
                const struct native_input_vertex v = {
                    .position = { point[0], point[1] },
                    .normalized = { 41 + 8 * record, 19 + 2 * record },
                    .signed_offset = -(int)record * 19,
                };
                memcpy((uint8_t *)vertices.data + PADDED_BASE + record * NATIVE_VERTEX_STRIDE, &v, sizeof(v));
            } else if (variable_patch) {
                const size_t byte = padded_input ? PADDED_BASE + (first_vertex + index) * PADDED_STRIDE + PADDED_ATTRIBUTE :
                    index * vertex_stride;
                memcpy((uint8_t *)vertices.data + byte, point, vertex_stride);
            }
            memcpy(packet.vertices[index], point, sizeof(packet.vertices[index]));
            packet.indices[index] = index;
        }
    }
    memcpy(arguments.data, (const uint8_t *)&packet + arguments_offset, arguments_bytes);

    const VkDescriptorSetLayoutBinding source_binding = { 640, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, NULL };
    const VkDescriptorSetLayoutBinding compute_bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { VN_TESS_SCRATCH_BINDINGS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutBinding domain_bindings[4];
    for (uint32_t i = 0; i < 4; i++)
        domain_bindings[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    const VkDescriptorPoolSize uniform_size = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 };
    const VkDescriptorPoolSize compute_sizes[] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 }, uniform_size };
    const VkDescriptorPoolSize domain_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 };
    const struct compute_resources app = allocate_shader_resources(device, &source_binding, 1, &uniform_size, 1, 0);
    const struct compute_resources compute = allocate_shader_resources(device, compute_bindings, 4, compute_sizes, 2,
        variable_patch ? sizeof(struct vn_tess_clip_dispatch) : 0);
    const struct compute_resources domain = allocate_shader_resources(device, domain_bindings, 4, &domain_size, 1,
        sizeof(struct vn_tess_domain_dispatch));
    const VkDescriptorBufferInfo buffers[] = {
        { data.handle, 0, VK_WHOLE_SIZE }, { state.handle, 0, VK_WHOLE_SIZE },
        { arguments.handle, 0, VK_WHOLE_SIZE },
        { state.handle, VN_TESS_STATE_FACTORS * sizeof(uint32_t), VN_TESS_MAX_PATCHES * sizeof(struct vn_tess_domain_patch) },
        { state.handle, VN_TESS_STATE_COUNTS * sizeof(uint32_t), VN_TESS_MAX_PATCHES * sizeof(struct vn_tess_domain_counts) },
        { state.handle, VN_TESS_STATE_POINTS * sizeof(uint32_t),
            VN_TESS_MAX_PATCHES * VN_TESS_MAX_DOMAIN_POINTS * sizeof(struct vn_tess_domain_point) },
        { state.handle, VN_TESS_STATE_INDICES * sizeof(uint32_t), VK_WHOLE_SIZE },
    };
    VkWriteDescriptorSet writes[7];
    for (uint32_t i = 0; i < 7; i++) {
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = i < 3 ? compute.set : domain.set, .dstBinding = i < 3 ? i : i - 3,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffers[i] };
    }
    vkUpdateDescriptorSets(device, 7, writes, 0, NULL);
    const VkCopyDescriptorSet copy = { .sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET,
        .srcSet = app.set, .srcBinding = source_binding.binding, .dstSet = compute.set,
        .dstBinding = VN_TESS_SCRATCH_BINDINGS, .descriptorCount = 1 };

    const VkShaderModule vs = load_shader(device, native_input ? "native-input.vert.spv" :
        variable_patch ? "patch.vert.spv" : "dxvk.vert.spv");
    const VkShaderModule capture_vs = native_input ? load_shader(device, "native-capture.vert.spv") : VK_NULL_HANDLE;
    const VkShaderModule hs = load_shader(device, variable_patch ? "patch.tesc.spv" : "dxvk.tesc.spv");
    const VkShaderModule ds = load_shader(device, variable_patch ? "patch.tese.spv" : "dxvk.tese.spv");
    const VkShaderModule gs = geometry ? load_shader(device, "source.geom.spv") : VK_NULL_HANDLE;
    const VkShaderModule replay_gs = geometry ? load_shader(device, "replay.geom.spv") : VK_NULL_HANDLE;
    const VkShaderModule fs = geometry_stream ? VK_NULL_HANDLE : load_shader(device, variable_patch ? "patch.frag.spv" : "dxvk.frag.spv");
    const VkShaderModule replay_vs = load_shader(device, geometry_stream ? "geometry.vert.spv" : "raster.vert.spv");
    VkVertexInputBindingDescription bindings[] = { native_input_bindings[0], native_input_bindings[1] };
    const VkVertexInputBindingDivisorDescriptionEXT divisor = { NATIVE_VALUE_BINDING, (uint32_t)instance_divisor };
    const VkPipelineVertexInputDivisorStateCreateInfoEXT divisors = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT,
        .vertexBindingDivisorCount = 1, .pVertexBindingDivisors = &divisor,
    };
    VkPipelineVertexInputStateCreateInfo layout = native_input_layout;
    if (instance_input) {
        bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
        layout.pVertexBindingDescriptions = bindings;
        layout.pNext = instance_divisor == 1 ? NULL : &divisors;
    }
    const VkPipeline native = graphics_pipeline_last_stage(device, app.layout, vs, hs, ds, gs, fs,
        VK_FORMAT_UNDEFINED, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, vertex_stride, patch_control_points, padded_input,
        native_input ? &layout : NULL);
    const VkPipeline input_capture = native_input ? graphics_pipeline_last_stage(device, app.layout, capture_vs,
        VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_FORMAT_UNDEFINED,
        VK_PRIMITIVE_TOPOLOGY_POINT_LIST, 0, 0, false, &layout) : VK_NULL_HANDLE;
    const VkPipeline raster = graphics_pipeline_last_stage(device, compute.layout, replay_vs, VK_NULL_HANDLE,
        VK_NULL_HANDLE, replay_gs, fs, VK_FORMAT_UNDEFINED, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
        VN_TESS_RASTER_VERTEX_VECTORS * sizeof(points[0]), 0, false, NULL);
    const VkPipeline control = load_compute(device, compute.layout, "ubo-control.comp.spv");
    const VkPipeline evaluation = load_compute(device, compute.layout, "ubo-evaluation.comp.spv");
    const VkPipeline generate = load_compute(device, domain.layout, "domain.comp.spv");
    const VkPipeline input_shader = variable_patch ? load_compute(device, compute.layout,
        native_input ? "native-input.comp.spv" : "input.comp.spv") : VK_NULL_HANDLE;
    const VkPipeline clip_shader = variable_patch ? load_compute(device, compute.layout, "statistics.comp.spv") : VK_NULL_HANDLE;
    VkQueryPool native_statistics = VK_NULL_HANDLE;
    if (variable_patch) {
        const VkQueryPoolCreateInfo query = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
            .queryCount = 1, .pipelineStatistics = (1u << VN_TESS_STATISTICS_COUNT) - 1,
        };
        check(vkCreateQueryPool(device, &query, NULL, &native_statistics), "variable-input-native-query-pool");
    }
    const VkShaderModule shaders[] = { vs, hs, ds, gs, replay_gs, fs, replay_vs, capture_vs };
    for (unsigned i = 0; i < sizeof(shaders) / sizeof(shaders[0]); i++)
        vkDestroyShaderModule(device, shaders[i], NULL);

    const struct target expected = create_target(physical, device, format, (VkExtent3D){ WIDTH, HEIGHT, 1 });
    const struct target actual = create_target(physical, device, format, (VkExtent3D){ WIDTH, HEIGHT, 1 });
    const struct buffer reference = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer pixels = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct command_resources commands = command_resources(device, family);
    const VkCommandBuffer cmd = commands.cmd;
    struct runtime_capture capture = { 0 };
    if (with_capture || visible_geometry)
        capture = create_runtime_capture(physical, device);
    struct buffer private_capture = { 0 }, private_cursors = { 0 };
    if (geometry_stream) {
        private_capture = create_buffer(physical, device, CAPTURE_RECORDS * CAPTURE_STRIDE,
            VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
        private_cursors = create_buffer(physical, device, 2 * sizeof(uint32_t),
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
    }
    struct visible_geometry_capture visible = { 0 };
    if (visible_geometry)
        visible = create_visible_geometry_capture(physical, device);
    const unsigned trials = visible_geometry ? 3 : 2;
    /* An emulated CPU can spend the first submission compiling the domain shader. */
    const uint64_t fence_timeout_ns = variable_patch ? UINT64_C(30000000000) : UINT64_C(10000000000);
    unsigned initial_left = WIDTH;
    for (unsigned slot = 0; slot < trials; slot++) {
        const bool truncated = slot == 2;
        const unsigned uniform = slot % 2;
        const unsigned shift = uniform * 2;
        const float configuration[] = { (float)shift * 2 / WIDTH, 0, 1, 0 };
        memcpy(uniforms[uniform].data, configuration, sizeof(configuration));
        const VkDescriptorBufferInfo uniform_info = { uniforms[uniform].handle, 0, VK_WHOLE_SIZE };
        const VkWriteDescriptorSet rebound = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = app.set, .dstBinding = source_binding.binding,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &uniform_info,
        };
        vkUpdateDescriptorSets(device, 1, &rebound, 1, &copy);
        memset(state.data, 0, state_bytes);
        const bool indexed_input = native_input && slot == 1;
        if (native_input) {
            memset((uint8_t *)arguments.data + arguments_bytes, 0xff, capture_bytes);
            uint8_t *commands = (uint8_t *)arguments.data + arguments_bytes + capture_bytes;
            const uint32_t batch_instances = instances / capture_draws;
            for (uint32_t i = 0; i < capture_draws; i++) {
                const uint32_t base = first_instance + i * batch_instances;
                const union vn_tess_draw_arguments args = indexed_input ?
                    (union vn_tess_draw_arguments){ .indexed = { vertex_count, batch_instances, 1, -2, base } } :
                    (union vn_tess_draw_arguments){ .vertices = { vertex_count, batch_instances, first_vertex, base } };
                memcpy(commands + i * sizeof(args), &args, sizeof(args));
            }
        }
        begin(cmd);
        if (native_statistics)
            vkCmdResetQueryPool(cmd, native_statistics, 0, 1);
        if (geometry_stream) {
            const uint32_t cursors[] = { 0, UINT32_MAX };
            vkCmdUpdateBuffer(cmd, private_cursors.handle, 0, sizeof(cursors), cursors);
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT);
        }
        if (with_capture || visible_geometry) {
            vkCmdResetQueryPool(cmd, capture.queries, 0, 2);
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
                VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT);
        }
        if (visible_geometry) {
            vkCmdFillBuffer(cmd, visible.counters.handle, 0, sizeof(uint32_t), 0);
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT);
        }
        begin_color(cmd, expected, true);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, native);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, app.layout, 0, 1, &app.set, 0, NULL);
        const VkDeviceSize base = padded_input || native_input ? PADDED_BASE : 0;
        if (native_input) {
            const VkDeviceSize strides[] = { NATIVE_VERTEX_STRIDE, NATIVE_VALUE_STRIDE };
            vkCmdBindVertexBuffers2(cmd, NATIVE_VERTEX_BINDING, 1, &vertices.handle, &base, &bound_vertex_bytes, &strides[0]);
            vkCmdBindVertexBuffers2(cmd, NATIVE_VALUE_BINDING, 1, &values.handle, &base, &value_bytes, &strides[1]);
            if (indexed_input)
                vkCmdBindIndexBuffer(cmd, input_index.handle, sizeof(uint32_t), VK_INDEX_TYPE_UINT32);
        } else if (padded_input) {
            const VkDeviceSize stride = PADDED_STRIDE;
            vkCmdBindVertexBuffers2(cmd, PADDED_BINDING, 1, &vertices.handle, &base, &bound_vertex_bytes, &stride);
        } else {
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.handle, &base);
        }
        if (with_capture)
            begin_runtime_capture(cmd, &capture, 0);
        if (native_statistics)
            vkCmdBeginQuery(cmd, native_statistics, 0, 0);
        if (native_input)
            native_input_draw(cmd, indexed_input, vertex_count, instances, first_vertex, first_instance);
        else
            vkCmdDraw(cmd, vertex_count, 1, first_vertex, geometry ? 11 : 0);
        if (native_statistics)
            vkCmdEndQuery(cmd, native_statistics, 0);
        if (with_capture)
            end_runtime_capture(cmd, &capture, 0);
        vkCmdEndRendering(cmd);
        read_color(cmd, expected, reference.handle);
        if (native_input)
            record_native_input_capture(device, cmd, input_capture, arguments.handle, capture_bytes,
                                        indexed_input, capture_draws);

        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute.layout, 0, 1, &compute.set, 0, NULL);
        if (input_shader) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, input_shader);
            vkCmdDispatch(cmd, patch_count, 1, 1);
            memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, control);
        vkCmdDispatch(cmd, patch_count, 1, 1);
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        const struct vn_tess_domain_dispatch limits = { patch_count, VN_TESS_MAX_DOMAIN_POINTS, VN_TESS_MAX_DOMAIN_INDICES };
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, domain.layout, 0, 1, &domain.set, 0, NULL);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, generate);
        vkCmdPushConstants(cmd, domain.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(limits), &limits);
        vkCmdDispatch(cmd, 1, 1, 1);
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute.layout, 0, 1, &compute.set, 0, NULL);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, evaluation);
        vkCmdDispatch(cmd, patch_count, 1, 1);
        if (clip_shader) {
            memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
            const struct vn_tess_clip_dispatch clip = { .depth_clip = 1, .vertices = 2 };
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, clip_shader);
            vkCmdPushConstants(cmd, compute.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(clip), &clip);
            vkCmdDispatch(cmd, patch_count, 1, 1);
        }
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT);

        begin_color(cmd, actual, true);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, raster);
        const VkDeviceSize start = VN_TESS_RASTER_START * sizeof(points[0]);
        vkCmdBindVertexBuffers(cmd, 0, 1, &data.handle, &start);
        vkCmdBindIndexBuffer(cmd, state.handle, VN_TESS_STATE_INDICES * sizeof(uint32_t), VK_INDEX_TYPE_UINT32);
        if (geometry_stream) {
            const VkDeviceSize start_cursor = 0, end_cursor = sizeof(uint32_t);
            const VkDeviceSize offset = 0, size = CAPTURE_RECORDS * CAPTURE_STRIDE;
            capture.bind(cmd, 0, 1, &private_capture.handle, &offset, &size);
            capture.begin(cmd, 0, 1, &private_cursors.handle, &start_cursor);
            for (unsigned i = 0; i < patch_count; i++)
                vkCmdDrawIndexedIndirect(cmd, state.handle, (VN_TESS_STATE_DRAW_START + i * VN_TESS_DRAW_WORDS) * sizeof(uint32_t), 1, 0);
            capture.end(cmd, 0, 1, &private_cursors.handle, &end_cursor);
        }
        if (with_capture)
            begin_runtime_capture(cmd, &capture, 1);
        if (visible_geometry) {
            const VkDeviceSize offset = 2 * sizeof(uint64_t), zero = 0;
            const VkDeviceSize size = (VISIBLE_CAPTURE_CAPACITY - truncated) * 2 * sizeof(float[4]);
            vkCmdBeginQuery(cmd, capture.queries, 0, 0);
            capture.bind(cmd, 0, 1, &visible.positions.handle, &offset, &size);
            capture.begin(cmd, 0, 1, &visible.counters.handle, &zero);
        }
        for (unsigned i = 0; i < patch_count; i++)
            vkCmdDrawIndexedIndirect(cmd, state.handle, (VN_TESS_STATE_DRAW_START + i * VN_TESS_DRAW_WORDS) * sizeof(uint32_t), 1, 0);
        if (with_capture)
            end_runtime_capture(cmd, &capture, 1);
        if (visible_geometry) {
            capture.end(cmd, 0, 0, NULL, NULL);
            vkCmdEndQuery(cmd, capture.queries, 0);
        }
        vkCmdEndRendering(cmd);
        if (visible_geometry)
            reduce_visible_geometry(cmd, capture.queries, &visible);
        read_color(cmd, actual, pixels.handle);
        memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        if (with_capture)
            memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
                VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        submit_commands(device, queue, cmd, variable_patch, fence_timeout_ns);

        unsigned used = 0, left = WIDTH, differences = 0;
        for (unsigned i = 0; i < WIDTH * HEIGHT; i++) {
            const uint8_t *pixel = (const uint8_t *)pixels.data + 4 * i;
            if (pixel[3]) {
                used++;
                if (i % WIDTH < left)
                    left = i % WIDTH;
            }
            differences += memcmp(pixel, (const uint8_t *)reference.data + 4 * i, 4) != 0;
        }
        const struct vn_tess_batch_statistics *stats = state.data;
        printf("VENUS_TESSELLATION_RESOURCES shift=%u left=%u pixels=%u differences=%u tcs=%u tes=%u gs=%u input_points=%u\n",
            shift, left, used, differences, stats->control, stats->evaluation, stats->geometry_invocations, patch_control_points);
        if (!slot)
            initial_left = left;
        const bool coverage = variable_patch ? used > 0 && left < WIDTH && left == initial_left + shift :
            visible_geometry ? used > 0 && used < 192 :
            used == (geometry_stream ? 0 : 192) && left == (geometry_stream ? WIDTH : 4 + shift);
        require(coverage && !differences &&
                stats->control == patch_count && stats->evaluation == 40 * instances && !stats->unsupported &&
                stats->geometry_invocations == (geometry_stream ? 64 : visible_geometry ? 32 : 0), "runtime-resources");
        if (native_input) {
            const uint32_t *records = (const uint32_t *)arguments.data + VN_TESS_CAPTURE_WORD;
            for (uint32_t i = 0; i < instances * vertex_count; i++) {
                const uint32_t relative_vertex = i % vertex_count;
                const uint32_t vertex = first_vertex + relative_vertex;
                const uint32_t instance = i / vertex_count;
                uint32_t fetched = vertex;
                if (instance_input)
                    fetched = first_instance + (instance_divisor ? instance / (uint32_t)instance_divisor : 0);
                const float *point = points[relative_vertex / patch_control_points * VN_TESS_FIXTURE_CONTROL_POINTS +
                                            relative_vertex % patch_control_points];
                const float x = ((22 + 6 * vertex) / 255.0f + vertex / 32.0f) * 0.125f + point[0];
                const float y = (17 + 13 * (int)fetched - 19 * (int)vertex + (int)(first_instance + instance)) / 512.0f + point[1];
                require(records[i * NATIVE_CAPTURE_WORDS] == vertex, "native-input-vertex-order");
                require(input[i][0] > x - 1e-6f && input[i][0] < x + 1e-6f &&
                        input[i][1] > y - 1e-6f && input[i][1] < y + 1e-6f && input[i][2] == 0,
                        "native-input-control-point");
            }
            printf("VENUS_TESSELLATION_NATIVE_INPUT indexed=%u records=%u words=%u control_points=%u "
                   "divisor=%d first_instance=%u instances=%u captures=%u\n",
                   indexed_input, instances * vertex_count, NATIVE_CAPTURE_WORDS, instances * vertex_count,
                   instance_divisor, first_instance, instances, capture_draws);
        }
        if (native_statistics) {
            uint64_t values[VN_TESS_STATISTICS_COUNT + 1];
            check(vkGetQueryPoolResults(device, native_statistics, 0, 1, sizeof(values), values, sizeof(values),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT), "variable-input-native-query");
            printf("VENUS_TESSELLATION_PATCH_STATISTICS ia=%llu/%llu vs=%llu gs=%llu/%llu clip=%llu/%llu "
                   "ps=%llu hs=%llu ds=%llu cs=%llu replay_clip=%u/%u available=%llu\n",
                (unsigned long long)values[0], (unsigned long long)values[1], (unsigned long long)values[2],
                (unsigned long long)values[3], (unsigned long long)values[4], (unsigned long long)values[5],
                (unsigned long long)values[6], (unsigned long long)values[7], (unsigned long long)values[8],
                (unsigned long long)values[9], (unsigned long long)values[10],
                stats->clipping_input, stats->clipping_output, (unsigned long long)values[11]);
            require(values[0] == instances * vertex_count && values[1] == patch_count && values[2] == values[0] &&
                !values[3] && !values[4] && values[5] == 32 * instances && values[6] == 32 * instances && values[7] > 0 &&
                values[8] == stats->control && values[9] == stats->evaluation && !values[10] && values[11] &&
                stats->clipping_input == values[5] && stats->clipping_output == values[6], "variable-input-statistics");
        }
        if (with_capture) {
            check_runtime_capture(device, &capture, slot, geometry_stream);
            const unsigned needed = geometry_stream ? 64 : 32;
            const unsigned expected_written[] = { needed, geometry_stream ? 36 : 18 };
            const unsigned primitive_bytes = (geometry_stream ? 1 : 2) * CAPTURE_STRIDE;
            const unsigned before = CAPTURE_PREFIX * CAPTURE_STRIDE + slot * needed * primitive_bytes;
            const unsigned after = *(const uint32_t *)capture.next[1].data;
            require(after - before == expected_written[slot] * primitive_bytes, "runtime-capture-written-delta");
            if (geometry_stream) {
                const uint32_t *cursors = private_cursors.data;
                require(cursors[0] == 0 && cursors[1] == needed * primitive_bytes, "runtime-capture-private-needed");
            } else {
                require(stats->domain_primitives == needed, "runtime-capture-domain-needed");
            }
        }
        if (visible_geometry) {
            const uint64_t *output = visible.positions.data;
            const uint32_t *reduced = visible.counters.data;
            printf("VENUS_TESSELLATION_GEOMETRY batch=%u written=%llu generated=%llu clipping_output=%u valid=%u\n",
                slot, (unsigned long long)output[0], (unsigned long long)output[1], reduced[0], reduced[2]);
            require(output[0] == 32u - truncated && output[1] == 32 && reduced[0] == (truncated ? 0 : 16) &&
                    !reduced[1] && reduced[2] == !truncated, "runtime-visible-geometry-statistics");
        }
        check(vkResetCommandBuffer(cmd, 0), "resources-reset");
    }

    vkDestroyCommandPool(device, commands.pool, NULL);
    if (with_capture || visible_geometry) {
        vkDestroyQueryPool(device, capture.queries, NULL);
        for (unsigned i = 0; i < 2; i++) {
            destroy_buffer(device, capture.data[i]);
            destroy_buffer(device, capture.next[i]);
        }
    }
    if (geometry_stream) {
        destroy_buffer(device, private_cursors);
        destroy_buffer(device, private_capture);
    }
    if (visible_geometry) {
        vkDestroyPipeline(device, visible.pipeline, NULL);
        destroy_compute_resources(device, visible.reduction);
        destroy_buffer(device, visible.positions);
        destroy_buffer(device, visible.counters);
    }
    vkDestroyQueryPool(device, native_statistics, NULL);
    const VkPipeline pipelines[] = { native, raster, control, evaluation, generate, input_shader, clip_shader, input_capture };
    for (unsigned i = 0; i < sizeof(pipelines) / sizeof(pipelines[0]); i++)
        vkDestroyPipeline(device, pipelines[i], NULL);
    destroy_compute_resources(device, app);
    destroy_compute_resources(device, compute);
    destroy_compute_resources(device, domain);
    destroy_target(device, expected);
    destroy_target(device, actual);
    if (variable_patch)
        destroy_buffer(device, vertices);
    if (native_input) {
        destroy_buffer(device, input_index);
        destroy_buffer(device, values);
    }
    const struct buffer owned[] = { data, state, arguments, uniforms[0], uniforms[1], reference, pixels };
    for (unsigned i = 0; i < sizeof(owned) / sizeof(owned[0]); i++)
        destroy_buffer(device, owned[i]);
}

static void run_tessellation_input(VkPhysicalDevice physical, VkDevice device, VkQueue queue,
                                   uint32_t family, const char *vertex_compute)
{
    enum { BASE_VERTEX = 4096 };
    const uint16_t identity[VN_TESS_INPUT_INDICES] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const uint16_t reordered[VN_TESS_INPUT_INDICES] = { 7, 7, 7, 7, 2, 5, 4, 6 };
    const struct {
        union vn_tess_draw_arguments draw;
        struct vn_tess_vertex_window window;
        const uint16_t *indices;
        uint32_t expected[VN_TESS_INPUT_INDICES];
        bool indexed;
    } tests[] = {
        { { .vertices = { 8, 2, BASE_VERTEX, 11 } }, { BASE_VERTEX, 8 }, identity,
          { BASE_VERTEX, BASE_VERTEX + 1, BASE_VERTEX + 2, BASE_VERTEX + 3, BASE_VERTEX + 4,
            BASE_VERTEX + 5, BASE_VERTEX + 6, BASE_VERTEX + 7 }, false },
        { { .vertices = { 4, 3, 2, 96 } }, { 0, 8 }, identity, { 2, 3, 4, 5 }, false },
        { { .indexed = { 4, 2, 4, -2, 1 } }, { 0, 8 }, reordered, { 0, 3, 2, 4 }, true },
    };
    const VkDeviceSize begin_input = offsetof(struct vn_tess_indirect, batch);
    const VkDeviceSize input_size = offsetof(struct vn_tess_indirect, fallback) - begin_input;
    const struct buffer source = create_buffer(physical, device, (BASE_VERTEX + 8) * sizeof(float[3]),
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    float (*vertices)[3] = source.data;
    for (unsigned i = 0; i < BASE_VERTEX + 8; i++) {
        vertices[i][0] = i;
        vertices[i][1] = i + 0.5f;
        vertices[i][2] = -((float)i + 1.f);
    }
    vertices[BASE_VERTEX][2] = -0.0f;
    const struct buffer inputs = create_buffer(physical, device, input_size,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer points = create_buffer(physical, device, VN_TESS_MAX_PATCHES * VN_TESS_FIXTURE_CONTROL_POINTS * sizeof(float[4]),
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { VN_TESS_SCRATCH_BINDINGS, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    const VkDescriptorPoolSize pool[] = {
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 },
    };
    const float scales[] = { 2, 4, 0, 0 };
    const struct buffer uniform = vertex_compute ?
        create_buffer(physical, device, sizeof(scales), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) : (struct buffer){ 0 };
    if (vertex_compute)
        memcpy(uniform.data, scales, sizeof(scales));
    const unsigned binding_count = vertex_compute ? 3 : 2;
    const struct compute_resources resources = allocate_shader_resources(device, bindings, binding_count, pool,
                                                                        vertex_compute ? 2 : 1, sizeof(uint32_t));
    const VkDescriptorBufferInfo buffers[] = {
        { points.handle, 0, VK_WHOLE_SIZE }, { inputs.handle, 0, VK_WHOLE_SIZE }, { uniform.handle, 0, sizeof(scales) },
    };
    VkWriteDescriptorSet writes[3];
    for (unsigned i = 0; i < binding_count; i++) {
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = resources.set, .dstBinding = bindings[i].binding, .descriptorCount = 1,
            .descriptorType = bindings[i].descriptorType, .pBufferInfo = &buffers[i] };
    }
    vkUpdateDescriptorSets(device, binding_count, writes, 0, NULL);
    const VkPipeline pipeline = load_compute(device, resources.layout, vertex_compute ? vertex_compute : "input.comp.spv");
    const struct command_resources commands = command_resources(device, family);
    for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        struct vn_tess_indirect packet = { 0 };
        require(vn_tess_replay_arguments(&tests[i].draw, tests[i].indexed, tests[i].window,
                                       VN_TESS_FIXTURE_CONTROL_POINTS, tests[i].indices, 8, &packet.batch),
            "normalize-tessellation-arguments");
        const uint32_t first_instance = tests[i].indexed ? tests[i].draw.indexed.firstInstance : tests[i].draw.vertices.firstInstance;
        require(packet.batch.firstInstance == first_instance, "tessellation-base-instance");
        memcpy(packet.indices, tests[i].indices, sizeof(packet.indices));
        const VkDeviceSize positions = offsetof(struct vn_tess_indirect, vertices) - begin_input;
        const VkBufferCopy consumed = {
            .srcOffset = tests[i].window.first * sizeof(float[3]), .dstOffset = positions,
            .size = tests[i].window.count * sizeof(float[3]),
        };
        const VkCommandBuffer cmd = commands.cmd;
        begin(cmd);
        vkCmdUpdateBuffer(cmd, inputs.handle, 0, positions, (const uint8_t *)&packet + begin_input);
        vkCmdCopyBuffer(cmd, source.handle, inputs.handle, 1, &consumed);
        memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, resources.layout, 0, 1, &resources.set, 0, NULL);
        const uint32_t input_parameter = vertex_compute ? tests[i].window.first : 0;
        vkCmdPushConstants(cmd, resources.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(input_parameter), &input_parameter);
        vkCmdDispatch(cmd, packet.batch.indexCount * packet.batch.instanceCount / VN_TESS_FIXTURE_CONTROL_POINTS, 1, 1);
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        submit(device, queue, cmd);

        const float (*captured)[4] = points.data;
        for (uint32_t v = 0; v < packet.batch.indexCount * packet.batch.instanceCount; v++) {
            const uint32_t index = tests[i].expected[v % packet.batch.indexCount];
            const uint32_t instance = first_instance + v / packet.batch.indexCount;
            float expected[4] = { vertices[index][0], vertices[index][1], vertices[index][2], 0.f };
            if (vertex_compute) {
                expected[0] = vertices[index][1] * scales[0] + index;
                expected[1] = vertices[index][0] + instance * scales[1];
            }
            require(!memcmp(captured[v], expected, sizeof(expected)), "tessellation-control-point-data");
        }
        printf("VENUS_TESSELLATION_INPUT indexed=%d first=%u first_instance=%u vertices=%u instances=%u\n",
            tests[i].indexed, tests[i].window.first, first_instance, packet.batch.indexCount, packet.batch.instanceCount);
        check(vkResetCommandBuffer(cmd, 0), "tessellation-input-reset");
    }
    VkDrawIndexedIndirectCommand rejected;
    const union vn_tess_draw_arguments outside = { .vertices = { 4, 1, 6, 0 } };
    require(!vn_tess_replay_arguments(&outside, false, (struct vn_tess_vertex_window){ 0, 8 },
                                      VN_TESS_FIXTURE_CONTROL_POINTS, identity, 8, &rejected),
        "reject-uncaptured-tessellation-vertices");
    vkDestroyCommandPool(device, commands.pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    destroy_compute_resources(device, resources);
    if (vertex_compute)
        destroy_buffer(device, uniform);
    destroy_buffer(device, points);
    destroy_buffer(device, inputs);
    destroy_buffer(device, source);
}

static bool stream_records_match(const float (*records)[8], const float (*native)[8],
                                 unsigned primitives, unsigned native_primitives)
{
    const float color[] = { 41.0f / 255.0f, 173.0f / 255.0f, 29.0f / 255.0f, 1 };
    bool matches = true;
    float twice_area = 0;
    for (unsigned i = 0; i < primitives; ++i) {
        const float (*triangle)[8] = records + 3 * i;
        if (native_primitives) {
            const float (*expected)[8] = native + 3 * (i % native_primitives);
            bool cycle = false;
            for (unsigned rotation = 0; rotation < 3; ++rotation) {
                bool correct = true;
                for (unsigned vertex = 0; vertex < 3; ++vertex)
                    correct &= !memcmp(triangle[vertex], expected[(vertex + rotation) % 3], sizeof(triangle[vertex]));
                cycle |= correct;
            }
            matches &= cycle;
            continue;
        }
        for (unsigned vertex = 0; vertex < 3; ++vertex) {
            const float *p = triangle[vertex];
            matches &= p[0] >= -0.87501f && p[1] >= -0.75001f &&
                (p[0] + 0.875f) * 2 + p[1] <= 0.75001f && p[2] == 0.5f && p[3] == 1;
            for (unsigned channel = 0; channel < 4; ++channel) {
                const float error = p[4 + channel] - color[channel];
                matches &= error >= -0.000001f && error <= 0.000001f;
            }
        }
        const float *a = triangle[0], *b = triangle[1], *c = triangle[2];
        const float area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
        matches &= area < 0 || area > 0;
        twice_area += area < 0 ? -area : area;
    }
    return matches && (native_primitives || (twice_area >= 19.124f && twice_area <= 19.126f));
}

static bool run_stream_records(VkPhysicalDevice physical, VkDevice device, VkQueue queue,
                               uint32_t family, const char *geometry_path, bool tessellated, uint32_t prefix,
                               bool dxvk_state)
{
    const float raw[][8] = {
        { -.875f, -.75f, .5f, 1, 1, 0, 0, 1 }, { -.625f, -.75f, .5f, 1, 0, 1, 0, 1 },
        { -.875f, -.50f, .5f, 1, 0, 0, 1, 1 }, { -.625f, -.75f, .5f, 1, 1, 1, 0, 1 },
        { -.375f, -.75f, .5f, 1, 0, 1, 1, 1 }, { -.625f, -.50f, .5f, 1, 1, 0, 1, 1 },
        { -.875f, -.50f, .5f, 1, 1, .5f, 0, 1 }, { -.625f, -.50f, .5f, 1, 0, .5f, 1, 1 },
        { -.875f, -.25f, .5f, 1, .2f, .6f, .8f, 1 },
    };
    const float patches[][3] = {
        { -1.75f, -1.50f, 4 }, { -0.25f, -1.50f, -7 }, { -1.75f, 1.50f, -7 }, { -0.25f, 1.50f, 41 },
        { 0.25f, -1.50f, 0 }, { 1.75f, -1.50f, -7 }, { 0.25f, 1.50f, -7 }, { 1.75f, 1.50f, 97 },
    };
    const PFN_vkCmdBindTransformFeedbackBuffersEXT bind =
        (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT");
    const PFN_vkCmdBeginTransformFeedbackEXT start =
        (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT");
    const PFN_vkCmdEndTransformFeedbackEXT end =
        (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT");
    const PFN_vkCmdBeginQueryIndexedEXT begin_stream_query =
        (PFN_vkCmdBeginQueryIndexedEXT)vkGetDeviceProcAddr(device, "vkCmdBeginQueryIndexedEXT");
    const PFN_vkCmdEndQueryIndexedEXT end_stream_query =
        (PFN_vkCmdEndQueryIndexedEXT)vkGetDeviceProcAddr(device, "vkCmdEndQueryIndexedEXT");
    require(bind && start && end, "stream-record-entry-points");
    require(!dxvk_state || (begin_stream_query && end_stream_query), "stream-record-indexed-query");

    const unsigned native_vertices = sizeof(raw) / sizeof(raw[0]);
    const unsigned native_primitives = native_vertices / 3;
    const unsigned primitives = 24 * 17;
    const unsigned instances = tessellated ? 17 : primitives / native_primitives;
    const VkDeviceSize bytes = 3 * primitives * sizeof(raw[0]);
    const VkDeviceSize capacity = bytes + 2 * sizeof(raw[0]);
    const VkDeviceSize input_bytes = tessellated ? sizeof(patches) : sizeof(raw);
    const struct buffer input = create_buffer(physical, device, input_bytes,
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    memcpy(input.data, tessellated ? (const void *)patches : raw, input_bytes);
    const struct buffer output = create_buffer(physical, device, capacity, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
    memset(output.data, 0xa5, capacity);
    const struct buffer cursor = create_buffer(physical, device, sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
    *(uint32_t *)cursor.data = prefix ? prefix : UINT32_MAX;

    VkQueryPoolCreateInfo query_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, .queryCount = 1 };
    VkQueryPool stream, statistics = VK_NULL_HANDLE;
    check(vkCreateQueryPool(device, &query_info, NULL, &stream), "stream-record-query");
    if (tessellated) {
        query_info.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
        query_info.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT;
        check(vkCreateQueryPool(device, &query_info, NULL, &statistics), "stream-record-statistics");
    }

    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "stream-record-layout");
    const VkShaderModule vs = load_shader(device, tessellated ? "dxvk.vert.spv" : "records.vert.spv");
    const VkShaderModule tcs = tessellated ? load_shader(device, "dxvk.tesc.spv") : VK_NULL_HANDLE;
    const VkShaderModule tes = tessellated ? load_shader(device, "dxvk.tese.spv") : VK_NULL_HANDLE;
    const VkShaderModule gs = load_shader(device, geometry_path);
    const VkVertexInputBindingDescription binding = { .binding = 0 };
    const VkVertexInputAttributeDescription attribute = { .format = VK_FORMAT_R32G32B32_SFLOAT };
    const VkPipelineVertexInputStateCreateInfo dynamic_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = 1, .pVertexAttributeDescriptions = &attribute,
    };
    const VkPipeline pipeline = graphics_pipeline_last_stage(device, layout, vs, tcs, tes, gs, VK_NULL_HANDLE,
        VK_FORMAT_UNDEFINED, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, tessellated ? sizeof(patches[0]) : sizeof(raw[0]),
        VN_TESS_FIXTURE_CONTROL_POINTS, false, dxvk_state ? &dynamic_input : NULL);
    vkDestroyShaderModule(device, gs, NULL);
    vkDestroyShaderModule(device, tes, NULL);
    vkDestroyShaderModule(device, tcs, NULL);
    vkDestroyShaderModule(device, vs, NULL);

    const struct target color = create_target(physical, device, format, (VkExtent3D){ WIDTH, HEIGHT, 1 });
    const struct command_resources commands = command_resources(device, family);
    const VkCommandBuffer cmd = commands.cmd;
    const VkDeviceSize zero = 0;
    begin(cmd);
    vkCmdResetQueryPool(cmd, stream, 0, 1);
    if (statistics)
        vkCmdResetQueryPool(cmd, statistics, 0, 1);
    begin_color(cmd, color, true);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    if (dxvk_state) {
        const VkDeviceSize stride = sizeof(patches[0]);
        vkCmdBindVertexBuffers2(cmd, 0, 1, &input.handle, &zero, &input_bytes, &stride);
    } else {
        vkCmdBindVertexBuffers(cmd, 0, 1, &input.handle, &zero);
    }
    bind(cmd, 0, 1, &output.handle, &zero, &capacity);
    if (statistics)
        vkCmdBeginQuery(cmd, statistics, 0, 0);
    if (!dxvk_state)
        vkCmdBeginQuery(cmd, stream, 0, 0);
    start(cmd, 0, prefix ? 1 : 0, prefix ? &cursor.handle : NULL, prefix ? &zero : NULL);
    if (dxvk_state)
        begin_stream_query(cmd, stream, 0, 0, 0);
    vkCmdDraw(cmd, tessellated ? sizeof(patches) / sizeof(patches[0]) : native_vertices, instances, 0, 0);
    if (dxvk_state)
        end_stream_query(cmd, stream, 0, 0);
    end(cmd, 0, 1, &cursor.handle, &zero);
    if (!dxvk_state)
        vkCmdEndQuery(cmd, stream, 0);
    if (statistics)
        vkCmdEndQuery(cmd, statistics, 0);
    vkCmdEndRendering(cmd);
    memory_barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    submit_commands(device, queue, cmd, true, UINT64_C(10000000000));

    uint64_t counts[2] = { 0 }, stages[4] = { 0 };
    const VkResult query = vkGetQueryPoolResults(device, stream, 0, 1, sizeof(counts), counts, sizeof(counts), VK_QUERY_RESULT_64_BIT);
    const VkResult stage_query = statistics ?
        vkGetQueryPoolResults(device, statistics, 0, 1, sizeof(stages), stages, sizeof(stages), VK_QUERY_RESULT_64_BIT) : VK_SUCCESS;
    const bool counters_ok = query == VK_SUCCESS && counts[0] == primitives && counts[1] == primitives &&
        *(const uint32_t *)cursor.data == prefix + bytes &&
        (!statistics || (stage_query == VK_SUCCESS && stages[0] == primitives && stages[1] == primitives &&
                         stages[2] == 34 && stages[3] == 323));
    bool guard = true;
    for (VkDeviceSize byte = 0; byte < prefix; ++byte)
        guard &= ((const uint8_t *)output.data)[byte] == 0xa5;
    for (VkDeviceSize byte = prefix + bytes; byte < capacity; ++byte)
        guard &= ((const uint8_t *)output.data)[byte] == 0xa5;
    const void *capture = (const uint8_t *)output.data + prefix;
    const bool records = stream_records_match(capture, raw, primitives, tessellated ? 0 : native_primitives);
    const bool match = counters_ok && guard && records;
    printf("WINETONG_VK_STREAM_RECORD route=%s module=%s start=%u written=%llu needed=%llu cursor=%u"
           " query=%d stages=%d bytes=%d guard=%d state=%s match=%d\n",
           tessellated ? "tess" : "native", geometry_path, prefix, (unsigned long long)counts[0], (unsigned long long)counts[1],
           *(const uint32_t *)cursor.data, query, stage_query, records, guard, dxvk_state ? "dxvk" : "static", match);
    if (!records) {
        const float (*captured)[8] = capture;
        for (unsigned i = 0; i < 9; ++i)
            printf("WINETONG_VK_STREAM_RECORD_VERTEX i=%u position=%.8g,%.8g,%.8g,%.8g color=%.8g,%.8g,%.8g,%.8g\n",
                   i, captured[i][0], captured[i][1], captured[i][2], captured[i][3],
                   captured[i][4], captured[i][5], captured[i][6], captured[i][7]);
    }
    vkDestroyCommandPool(device, commands.pool, NULL);
    destroy_target(device, color);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyQueryPool(device, statistics, NULL);
    vkDestroyQueryPool(device, stream, NULL);
    destroy_buffer(device, cursor);
    destroy_buffer(device, output);
    destroy_buffer(device, input);
    return match;
}

int main(int argc, char **argv)
{
    const bool stream_records = argc >= 4 && argc <= 6 && !strcmp(argv[1], "--stream-triangle-records");
    const bool stream_tessellated = stream_records && !strcmp(argv[2], "tess");
    bool stream_prefix = false, stream_dxvk_state = false;
    require(!stream_records || stream_tessellated || !strcmp(argv[2], "native"), "stream-record-route");
    for (int i = 4; stream_records && i < argc; ++i) {
        if (!strcmp(argv[i], "--prefix16") && !stream_prefix)
            stream_prefix = true;
        else if (!strcmp(argv[i], "--dxvk-state") && stream_tessellated && !stream_dxvk_state)
            stream_dxvk_state = true;
        else
            require(false, "stream-record-option");
    }
    const bool tessellation_input = (argc == 2 || argc == 3) && !strcmp(argv[1], "--tessellation-input");
    const bool runtime_geometry = argc == 2 && !strcmp(argv[1], "--runtime-resources-geometry");
    const bool padded_input = argc == 3 && !strcmp(argv[1], "--runtime-patch-control-points") &&
        !strcmp(argv[2], "--padded-input");
    const bool instance_input = argc == 4 && !strcmp(argv[1], "--runtime-patch-control-points") &&
        !strcmp(argv[2], "--instance-divisor");
    int32_t instance_divisor = -1;
    if (instance_input) {
        require(argv[3][0] >= '0' && argv[3][0] <= '2' && !argv[3][1], "instance-divisor-0-1-2");
        instance_divisor = argv[3][0] - '0';
    }
    const bool native_input = instance_input || (argc == 3 && !strcmp(argv[1], "--runtime-patch-control-points") &&
        !strcmp(argv[2], "--native-input"));
    const bool variable_patch = padded_input || native_input || (argc == 2 && !strcmp(argv[1], "--runtime-patch-control-points"));
    const bool visible_geometry = argc == 2 && !strcmp(argv[1], "--runtime-visible-geometry");
    const bool runtime_xfb = runtime_geometry || (argc == 2 && !strcmp(argv[1], "--runtime-resources-xfb"));
    const bool runtime_resources = runtime_xfb || visible_geometry || variable_patch || (argc == 2 && !strcmp(argv[1], "--runtime-resources"));
    const bool counted_mode = argc == 2 || (argc == 3 && !strcmp(argv[2], "--venus"));
    const bool ordinary_counted_occlusion = counted_mode && !strcmp(argv[1], "--ordinary-query-counted-occlusion");
    const bool counted_occlusion = ordinary_counted_occlusion ||
                                   (counted_mode && !strcmp(argv[1], "--triangle-query-counted-occlusion"));
    const bool counted_batches = counted_occlusion || (counted_mode && !strcmp(argv[1], "--triangle-query-counted-batches"));
    const bool lifecycle_no_wait = argc == 3 && !strcmp(argv[2], "--no-wait");
    const bool multi_indirect = (argc == 2 || lifecycle_no_wait) && !strcmp(argv[1], "--triangle-query-multi-indirect");
    const bool lifecycle_xfb = multi_indirect || ((argc == 2 || lifecycle_no_wait) && !strcmp(argv[1], "--triangle-query-xfb"));
    const bool multi_cut = multi_indirect || ((argc == 2 || lifecycle_no_wait) && !strcmp(argv[1], "--triangle-query-multi-cut"));
    const bool lifecycle = lifecycle_xfb || multi_cut || ((argc == 2 || lifecycle_no_wait) && !strcmp(argv[1], "--triangle-query-lifecycle"));
    const bool transform_feedback = runtime_xfb || visible_geometry || lifecycle_xfb || stream_records ||
                                    native_input || ordinary_counted_occlusion;
    const bool triangle = lifecycle || (argc == 2 && !strcmp(argv[1], "--triangle-256"));
    const bool stress = argc == 5 && !strcmp(argv[1], "--batches-large");
    const char *batch_mode = argc == 5 ? argv[1] : "";
    const bool legacy_shared_msaa = !strcmp(batch_mode, "--recorded-legacy-shared-batch-msaa");
    const bool legacy_shared = legacy_shared_msaa || !strcmp(batch_mode, "--recorded-legacy-shared-batch");
    const bool shared_msaa = legacy_shared_msaa || !strcmp(batch_mode, "--recorded-shared-batch-msaa");
    const bool shared = legacy_shared || shared_msaa || !strcmp(batch_mode, "--recorded-shared-batch");
    const bool legacy_group_msaa = argc == 5 && !strcmp(argv[1], "--recorded-legacy-group-batches-msaa");
    const bool legacy_group = legacy_group_msaa || (argc == 5 && !strcmp(argv[1], "--recorded-legacy-group-batches"));
    const bool legacy_msaa = legacy_group_msaa || (argc == 5 && !strcmp(argv[1], "--recorded-legacy-batches-msaa"));
    const bool legacy_submit = legacy_shared || legacy_group || legacy_msaa || (argc == 5 && !strcmp(argv[1], "--recorded-legacy-batches"));
    const bool grouped_msaa = legacy_group_msaa || (argc == 5 && !strcmp(argv[1], "--recorded-group-batches-msaa"));
    const bool grouped = legacy_group || grouped_msaa || (argc == 5 && !strcmp(argv[1], "--recorded-group-batches"));
    const enum batch_grouping grouping = shared ? SHARED_BATCH : grouped ? SEPARATE_BATCHES : NO_GROUP;
    const bool recorded_msaa = shared_msaa || legacy_msaa || grouped_msaa ||
                               (argc == 5 && !strcmp(argv[1], "--recorded-queued-batches-msaa"));
    const bool recorded = legacy_submit || grouping != NO_GROUP || recorded_msaa ||
                          (argc == 5 && !strcmp(argv[1], "--recorded-queued-batches"));
    const bool runtime_msaa = argc == 5 && !strcmp(argv[1], "--runtime-batches-msaa");
    const bool logical_tessellation = argc == 7 && !strcmp(argv[1], "--logical-tess-batches");
    const bool runtime = logical_tessellation || runtime_msaa || (argc == 5 && !strcmp(argv[1], "--runtime-batches"));
    const bool driver_msaa = runtime_msaa || recorded_msaa || (argc == 5 && !strcmp(argv[1], "--driver-queued-batches-msaa"));
    const bool driver_submit = runtime || recorded || driver_msaa || (argc == 5 && !strcmp(argv[1], "--driver-queued-batches"));
    const bool msaa = driver_msaa || (argc == 5 && !strcmp(argv[1], "--queued-batches-msaa"));
    const bool ordered = driver_submit || msaa || (argc == 5 && !strcmp(argv[1], "--queued-batches"));
    const bool batch = ordered || stress || (argc == 5 && !strcmp(argv[1], "--batches"));
    const bool with_resources = argc == 10 && !strcmp(argv[8], "--resources");
    require(argc == 8 || batch || with_resources || triangle || counted_batches || runtime_resources || tessellation_input || stream_records,
            "usage: native.vert native.tesc native.tese native.frag tesc.comp tese.comp replay.vert [--resources shift-in-pixels]"
                              " | --batches[-large] or --[driver-|recorded-]queued-batches[-msaa] batches.comp replay.vert native.frag | --runtime-batches[-msaa] batches.comp instances.vert native.frag"
                              " | --recorded-legacy-batches[-msaa] batches.comp replay.vert native.frag"
                              " | --recorded-[legacy-]group-batches[-msaa] batches.comp replay.vert native.frag"
                              " | --recorded-[legacy-]shared-batch[-msaa] batches.comp replay.vert native.frag"
                              " | --logical-tess-batches batches.comp dxvk.instance.vert dxvk.frag dxvk.tesc dxvk.tese | --triangle-256"
                              " | --runtime-resources[-xfb|-geometry] | --runtime-visible-geometry | --runtime-patch-control-points [--padded-input|--native-input|--instance-divisor 0|1|2]"
                              " | --tessellation-input [vertex.comp.spv] | --stream-triangle-records native|tess geometry.spv [--prefix16] [--dxvk-state]"
                              " | --triangle-query-lifecycle or --triangle-query-xfb or --triangle-query-multi-cut"
                              " or --triangle-query-multi-indirect [--no-wait] | --triangle-query-counted-{batches,occlusion} [--venus]"
                              " | --ordinary-query-counted-occlusion [--venus]");
    char *offset_end = NULL;
    const long x_offset = with_resources ? strtol(argv[9], &offset_end, 10) : 0;
    require(!with_resources || (*argv[9] && !*offset_end && x_offset >= -2 && x_offset <= 2), "resource-shift");
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, NULL), "device-count");
    require(count == 1, "select-one-icd");
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical-device");
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf(VULKAN_TEST_TAG " device=%s\n", properties.deviceName);
    fflush(stdout);

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-family-allocation");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    uint32_t family = 0;
    while (family < count && (families[family].queueFlags & required) != required)
        family++;
    require(family < count, "graphics-compute-queue");
    require(!lifecycle || families[family].timestampValidBits, "lifecycle-timestamps-supported");
    uint32_t signal_family = family;
    if (batch && families[family].queueCount < 2) {
        signal_family = 0;
        while (signal_family < count && (signal_family == family || families[signal_family].queueCount == 0))
            signal_family++;
    }
    const bool different_family = batch && signal_family < count && signal_family != family;
    const bool same_family = batch && signal_family == family;
    free(families);
    const float priorities[] = { 1, 1 };
    const VkDeviceQueueCreateInfo queue_info[] = {
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
          .queueCount = 1 + same_family, .pQueuePriorities = priorities },
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = signal_family,
          .queueCount = 1, .pQueuePriorities = priorities },
    };
    VkPhysicalDeviceVulkan11Features features11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .shaderDrawParameters = logical_tessellation || ordinary_counted_occlusion,
    };
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &features11,
        .vulkanMemoryModel = !batch || logical_tessellation,
        .timelineSemaphore = batch || lifecycle,
        .drawIndirectCount = counted_batches,
        .hostQueryReset = lifecycle,
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &features12,
        .dynamicRendering = VK_TRUE,
        .synchronization2 = (driver_submit && !legacy_submit) || triangle || counted_batches ||
                            variable_patch || stream_records,
        .maintenance4 = runtime_resources || tessellation_input,
    };
    const VkPhysicalDeviceFeatures features = { .tessellationShader = !batch || logical_tessellation, .shaderClipDistance = VK_TRUE,
        .shaderCullDistance = VK_TRUE, .occlusionQueryPrecise = batch || lifecycle || counted_occlusion,
        .drawIndirectFirstInstance = runtime || triangle || counted_batches || runtime_geometry || variable_patch || stream_tessellated,
        .multiDrawIndirect = multi_indirect || counted_batches,
        .geometryShader = runtime_geometry || visible_geometry || stream_records,
        .pipelineStatisticsQuery = lifecycle || counted_batches || variable_patch || stream_tessellated,
        .fragmentStoresAndAtomics = lifecycle || counted_batches || variable_patch || stream_tessellated };
    const VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb_features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, .pNext = &features13, .transformFeedback = VK_TRUE,
        .geometryStreams = stream_records,
    };
    const bool divisor_extension = instance_input && instance_divisor != 1;
    const VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT divisor_features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT,
        .pNext = (void *)&xfb_features, .vertexAttributeInstanceRateDivisor = VK_TRUE,
        .vertexAttributeInstanceRateZeroDivisor = instance_divisor == 0,
    };
    const char *extensions[] = { VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME };
    const void *feature_chain = transform_feedback ? (const void *)&xfb_features : &features13;
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = divisor_extension ? &divisor_features : feature_chain,
        .queueCreateInfoCount = 1 + different_family, .pQueueCreateInfos = queue_info, .pEnabledFeatures = &features,
        .enabledExtensionCount = transform_feedback + divisor_extension, .ppEnabledExtensionNames = extensions,
    };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    if (stream_records) {
        const bool match = run_stream_records(physical, device, queue, family, argv[3], stream_tessellated,
                                              stream_prefix ? 16 : 0, stream_dxvk_state);
        vkDestroyDevice(device, NULL);
        vkDestroyInstance(instance, NULL);
        return !match;
    }
    if (runtime_resources || tessellation_input) {
        if (tessellation_input)
            run_tessellation_input(physical, device, queue, family, argc == 3 ? argv[2] : NULL);
        else
            run_runtime_resources(physical, device, queue, family, runtime_xfb, runtime_geometry, visible_geometry,
                                  variable_patch ? 3 : VN_TESS_FIXTURE_CONTROL_POINTS, padded_input, native_input, instance_divisor);
        vkDestroyDevice(device, NULL);
        vkDestroyInstance(instance, NULL);
        return 0;
    }
    if (counted_batches) {
        require(properties.limits.maxDrawIndirectCount >= COUNTED_DRAW_EXCESS, "counted-max-draw-count");
        run_counted_batches(physical, device, queue, family, argc == 3, counted_occlusion, ordinary_counted_occlusion, true);
        if (ordinary_counted_occlusion)
            run_counted_batches(physical, device, queue, family, argc == 3, true, true, false);
        vkDestroyDevice(device, NULL);
        vkDestroyInstance(instance, NULL);
        return 0;
    }
    if (triangle) {
        run_triangle_execution(physical, device, queue, family, lifecycle, lifecycle_no_wait, lifecycle_xfb, multi_cut, multi_indirect);
        vkDestroyDevice(device, NULL);
        vkDestroyInstance(instance, NULL);
        return 0;
    }
    if (batch) {
        VkQueue signal_queue = VK_NULL_HANDLE;
        if (different_family || same_family)
            vkGetDeviceQueue(device, signal_family, same_family ? 1 : 0, &signal_queue);
        run_batches(physical, device, queue, signal_queue, family, argv + 2, stress, ordered, msaa,
                    driver_submit, recorded, legacy_submit, grouping, runtime, logical_tessellation);
        vkDestroyDevice(device, NULL);
        vkDestroyInstance(instance, NULL);
        return 0;
    }

    const struct buffer data = create_buffer(physical, device, (OUTPUT_START + PATCHES * POINTS * 2) * 4 * sizeof(float),
                                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const struct buffer counters = create_buffer(physical, device, PATCHES * POINTS * sizeof(uint32_t),
                                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    const struct buffer index = create_buffer(physical, device, INDEX_COUNT * sizeof(uint16_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    struct buffer readbacks[3];
    struct target targets[3];
    for (unsigned i = 0; i < 3; i++) {
        readbacks[i] = create_buffer(physical, device, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        targets[i] = create_target(physical, device, format, (VkExtent3D){ WIDTH, HEIGHT, 1 });
    }
    const float control_points[PATCHES * 4][4] = {
        { -1.75f, -1.50f, 4 }, { -0.25f, -1.50f, -7 }, { -1.75f, 1.50f, -7 }, { -0.25f, 1.50f, 41 },
        {  0.25f, -1.50f, 4 }, {  1.75f, -1.50f, -7 }, {  0.25f, 1.50f, -7 }, {  1.75f, 1.50f, 97 },
        { -1.75f, -1.50f, 0 }, {  1.75f, -1.50f, -7 }, { -1.75f, 1.50f, -7 }, {  1.75f, 1.50f, 61 },
    };
    memcpy(data.data, control_points, sizeof(control_points));
    memset(counters.data, 0, PATCHES * POINTS * sizeof(uint32_t));
    uint16_t *indices = index.data;
    for (unsigned patch = 0; patch < ACTIVE_PATCHES; patch++)
        for (unsigned line = 0; line < LINES; line++)
            for (unsigned segment = 0; segment < SEGMENTS; segment++) {
                const unsigned base = patch * POINTS + line * (SEGMENTS + 1) + segment;
                *indices++ = base;
                *indices++ = base + 1;
            }

    struct buffer constants = { 0 };
    if (with_resources) {
        const float configuration[] = { (float)x_offset * 2 / WIDTH, 0, 1, 0 };
        constants = create_buffer(physical, device, sizeof(configuration), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        memcpy(constants.data, configuration, sizeof(configuration));
    }
    const struct compute_resources resources = compute_resources(device, data, counters, constants, 0);
    const VkPipelineLayout layout = resources.layout;
    const VkDescriptorSet set = resources.set;
    VkShaderModule shaders[7];
    for (unsigned i = 0; i < 7; i++)
        shaders[i] = load_shader(device, argv[i + 1]);
    const VkPipeline native = graphics_pipeline(device, layout, shaders[0], shaders[1], shaders[2], shaders[3],
                                                VK_FORMAT_UNDEFINED, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, 4 * sizeof(float));
    const VkPipeline replay = graphics_pipeline(device, layout, shaders[6], VK_NULL_HANDLE, VK_NULL_HANDLE, shaders[3],
                                                VK_FORMAT_UNDEFINED, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, 8 * sizeof(float));
    const VkPipeline control = compute_pipeline(device, layout, shaders[4]);
    const VkPipeline evaluation = compute_pipeline(device, layout, shaders[5]);
    for (unsigned i = 0; i < 7; i++)
        vkDestroyShaderModule(device, shaders[i], NULL);

    const struct command_resources commands = command_resources(device, family);
    const VkCommandBuffer cmd = commands.cmd;
    begin(cmd);
    if (with_resources)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
    draw_and_read(cmd, targets[0], native, data.handle, VK_NULL_HANDLE, readbacks[0].handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, control);
    vkCmdDispatch(cmd, PATCHES, 1, 1);
    memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, evaluation);
    vkCmdDispatch(cmd, PATCHES, 1, 1);
    memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                   VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_HOST_READ_BIT);
    draw_and_read(cmd, targets[1], replay, data.handle, index.handle, readbacks[1].handle);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    submit(device, queue, cmd);
    const uint32_t *counts = counters.data;
    unsigned total = 0;
    for (unsigned i = 0; i < PATCHES * POINTS; i++) {
        require(counts[i] == (i < ACTIVE_PATCHES * POINTS), "per-domain-invocation");
        total += counts[i];
    }
    const uint8_t *original = readbacks[0].data;
    const uint8_t *computed = readbacks[1].data;
    unsigned left = 0, right = 0, differences = 0;
    unsigned left_x = WIDTH;
    const unsigned left_tag = with_resources ? 47 : 41;
    const unsigned right_tag = with_resources ? 110 : 97;
    for (unsigned i = 0; i < IMAGE_BYTES; i += 4) {
        if (original[i + 3] && original[i] == left_tag) {
            unsigned x = (i / 4) % WIDTH;
            left_x = left_x > x ? x : left_x;
            left++;
        }
        right += original[i + 3] && original[i] == right_tag;
        differences += memcmp(original + i, computed + i, 4) != 0;
    }
    printf(VULKAN_TEST_TAG " invocations=%u left=%u right=%u differences=%u\n", total, left, right, differences);
    require(left == 96 && right == 96 && differences == 0, "native-images");
    if (with_resources)
        require(left_x == (unsigned)(4 + x_offset), "application-constant-buffer");

    /* Modify only the already computed right-hand patch. Native tessellation would not see this marker. */
    float (*vectors)[4] = data.data;
    for (unsigned i = POINTS; i < ACTIVE_PATCHES * POINTS; i++)
        vectors[OUTPUT_START + 2 * i + 1][0] = 211.0f / 255.0f;
    check(vkResetCommandBuffer(cmd, 0), "reset-command-buffer");
    begin(cmd);
    draw_and_read(cmd, targets[2], replay, data.handle, index.handle, readbacks[2].handle);
    memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    submit(device, queue, cmd);
    const uint8_t *marked = readbacks[2].data;
    unsigned markers = 0;
    for (unsigned i = 0; i < IMAGE_BYTES; i += 4) {
        const bool right_pixel = original[i + 3] && original[i] == right_tag;
        require(marked[i] == (right_pixel ? 211 : original[i]) && !memcmp(original + i + 1, marked + i + 1, 3),
                "consumed-compute-output");
        markers += right_pixel;
    }

    printf(VULKAN_TEST_TAG " result=pass invocations=%u source_pixels=%u output_markers=%u left_x=%u resources=%u\n",
           total, left + right, markers, left_x, with_resources);
    vkDestroyCommandPool(device, commands.pool, NULL);
    vkDestroyPipeline(device, native, NULL);
    vkDestroyPipeline(device, replay, NULL);
    vkDestroyPipeline(device, control, NULL);
    vkDestroyPipeline(device, evaluation, NULL);
    destroy_compute_resources(device, resources);
    for (unsigned i = 0; i < 3; i++) {
        destroy_target(device, targets[i]);
        destroy_buffer(device, readbacks[i]);
    }
    destroy_buffer(device, index);
    destroy_buffer(device, counters);
    destroy_buffer(device, data);
    if (with_resources)
        destroy_buffer(device, constants);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
