/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "../vn_xfb_streams.h"

/* The explicit GS from d3d11-stream-probe.c passes SV_POSITION to stream zero. */
static const float vertices[][4] = {
    { 1.0f, 2.0f, 3.0f, 4.0f }, { -2.0f, 0.5f, 7.0f, 1.0f }, { 3.0f, 5.0f, -1.0f, 0.0f },
};

static void require(int condition, const char *step)
{
    if (condition)
        return;
    fprintf(stderr, "WINETONG_VK_STREAM_ERROR step=%s\n", step);
    exit(1);
}

static void check(VkResult result, const char *step)
{
    if (result == VK_SUCCESS)
        return;
    fprintf(stderr, "WINETONG_VK_STREAM_ERROR step=%s result=%d\n", step, result);
    exit(1);
}

struct buffer {
    VkBuffer handle;
    VkDeviceMemory memory;
    void *data;
};

static struct buffer create_buffer(VkPhysicalDevice physical, VkDevice device, VkDeviceSize size,
                                   VkBufferUsageFlags usage)
{
    struct buffer buffer;
    const VkBufferCreateInfo create = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size, .usage = usage };
    check(vkCreateBuffer(device, &create, NULL, &buffer.handle), "buffer");
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t index = 0;
    for (; index < memory.memoryTypeCount; ++index)
        if ((requirements.memoryTypeBits & (1u << index)) &&
            (memory.memoryTypes[index].propertyFlags & flags) == flags)
            break;
    require(index < memory.memoryTypeCount, "host-coherent-buffer-memory");
    const VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = index };
    check(vkAllocateMemory(device, &alloc, NULL, &buffer.memory), "allocate");
    check(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0), "bind-buffer");
    check(vkMapMemory(device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.data), "map");
    return buffer;
}

static void destroy_buffer(VkDevice device, struct buffer buffer)
{
    vkUnmapMemory(device, buffer.memory);
    vkDestroyBuffer(device, buffer.handle, NULL);
    vkFreeMemory(device, buffer.memory, NULL);
}

enum { CAPTURE_WIDTH = 4, CAPTURE_HEIGHT = 2, CAPTURE_PIXELS = CAPTURE_WIDTH * CAPTURE_HEIGHT };

struct capture_image {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkImageAspectFlags aspect;
    VkImageLayout layout;
};

static struct capture_image create_capture_image(VkDevice device, VkFormat format, VkImageAspectFlags aspect)
{
    const bool color = aspect == VK_IMAGE_ASPECT_COLOR_BIT;
    const VkImageUsageFlags attachment = color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT :
                                                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    struct capture_image image = { .aspect = aspect, .layout = color ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL :
                                                                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    const VkImageCreateInfo create = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = { CAPTURE_WIDTH, CAPTURE_HEIGHT, 1 },
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = attachment | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    check(vkCreateImage(device, &create, NULL, &image.image), "capture-attachment-image");
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, image.image, &requirements);
    require(requirements.memoryTypeBits != 0, "capture-attachment-memory-type");
    const VkMemoryAllocateInfo allocation = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = __builtin_ctz(requirements.memoryTypeBits) };
    check(vkAllocateMemory(device, &allocation, NULL, &image.memory), "capture-attachment-memory");
    check(vkBindImageMemory(device, image.image, image.memory, 0), "capture-attachment-bind");
    const VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image.image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = { aspect, 0, 1, 0, 1 } };
    check(vkCreateImageView(device, &view, NULL, &image.view), "capture-attachment-view");
    return image;
}

static void destroy_capture_image(VkDevice device, struct capture_image image)
{
    vkDestroyImageView(device, image.view, NULL);
    vkDestroyImage(device, image.image, NULL);
    vkFreeMemory(device, image.memory, NULL);
}

static const VkPipelineStageFlags attachment_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
static const VkAccessFlags attachment_writes = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

static void capture_image_layout(VkCommandBuffer cmd, const struct capture_image images[2], bool readback)
{
    VkImageMemoryBarrier barriers[2];
    for (uint32_t i = 0; i < 2; ++i) {
        const VkAccessFlags writes = images[i].aspect == VK_IMAGE_ASPECT_COLOR_BIT ?
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        barriers[i] = (VkImageMemoryBarrier) { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = readback ? writes : 0, .dstAccessMask = readback ? VK_ACCESS_TRANSFER_READ_BIT : writes,
            .oldLayout = readback ? images[i].layout : VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = readback ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : images[i].layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = images[i].image, .subresourceRange = { images[i].aspect, 0, 1, 0, 1 } };
    }
    vkCmdPipelineBarrier(cmd, readback ? attachment_stages : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         readback ? VK_PIPELINE_STAGE_TRANSFER_BIT : attachment_stages,
                         0, 0, NULL, 0, NULL, 2, barriers);
}

static void copy_capture_images(VkCommandBuffer cmd, const struct capture_image images[2], VkBuffer readback)
{
    capture_image_layout(cmd, images, true);
    for (uint32_t i = 0; i < 2; ++i) {
        const VkBufferImageCopy copy = { .bufferOffset = i * CAPTURE_PIXELS * 4,
            .imageSubresource = { images[i].aspect, 0, 0, 1 },
            .imageExtent = { CAPTURE_WIDTH, CAPTURE_HEIGHT, 1 } };
        vkCmdCopyImageToBuffer(cmd, images[i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    }
}

static void attachment_reload_barrier(VkCommandBuffer cmd, const VkRenderingInfo *render)
{
    if (!render->colorAttachmentCount)
        return;
    const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = attachment_writes, .dstAccessMask = attachment_writes |
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT };
    vkCmdPipelineBarrier(cmd, attachment_stages, attachment_stages, 0, 1, &barrier, 0, NULL, 0, NULL);
}

static void clear_capture_pixel(VkCommandBuffer cmd, uint32_t x)
{
    const VkClearAttachment values[] = {
        { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .clearValue.color.float32 = { !x, x, 0, 1 } },
        { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue.depthStencil.depth = x ? .75f : .25f },
    };
    const VkClearRect area = { .rect = { .offset = { x, 0 }, .extent = { 1, 1 } }, .layerCount = 1 };
    vkCmdClearAttachments(cmd, 2, values, 1, &area);
}

static bool check_capture_images(const struct buffer *readback, bool rasterizes)
{
    const uint8_t (*color)[4] = readback->data;
    const float *depth = (const float *)(color + CAPTURE_PIXELS);
    bool match = true;
    for (uint32_t i = 0; i < CAPTURE_PIXELS; ++i) {
        const bool drawn = rasterizes && i == 2;
        const uint8_t expected[] = { i == 0 || drawn ? 255 : 0, i == 1 || drawn ? 255 : 0,
            i >= 2 && !drawn ? 255 : 0, 255 };
        const float expected_depth = i == 0 ? .25f : i == 1 ? .75f : drawn ? .125f : .625f;
        if (memcmp(color[i], expected, sizeof(expected)) || depth[i] != expected_depth) {
            printf("WINETONG_XFB_ATTACHMENT_PIXEL index=%u color=%u,%u,%u,%u depth=%g\n",
                   i, color[i][0], color[i][1], color[i][2], color[i][3], depth[i]);
            match = false;
        }
    }
    printf("WINETONG_XFB_ATTACHMENTS match=%d pixels=%u raster=%d\n", match, CAPTURE_PIXELS, rasterizes);
    return match;
}

static VkShaderModuleCreateInfo read_shader(const char *path)
{
    FILE *file = fopen(path, "rb");
    require(file && fseek(file, 0, SEEK_END) == 0, "open-shader");
    const long length = ftell(file);
    require(length > 0 && length % 4 == 0 && fseek(file, 0, SEEK_SET) == 0, "shader-size");
    uint32_t *code = malloc(length);
    require(code && fread(code, 1, length, file) == (size_t)length, "read-shader");
    fclose(file);
    return (VkShaderModuleCreateInfo) { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = length, .pCode = code };
}

static VkShaderModule load_shader(VkDevice device, const char *path)
{
    const VkShaderModuleCreateInfo info = read_shader(path);
    VkShaderModule shader;
    check(vkCreateShaderModule(device, &info, NULL, &shader), "shader-module");
    free((void *)info.pCode);
    return shader;
}

static VkPipeline create_pipeline(VkDevice device, VkRenderPass pass, VkPipelineLayout layout,
                                  VkShaderModule vs, VkShaderModule gs, VkShaderModule fs, VkBool32 discard,
                                  VkBool32 geometry_streams, VkFormat vertex_format,
                                  VkPrimitiveTopology topology, bool attachments, bool dynamic_stride)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_GEOMETRY_BIT, .module = gs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" },
    };
    const VkVertexInputBindingDescription binding = { .stride = sizeof(vertices[0]) };
    const VkVertexInputAttributeDescription attribute = { .format = vertex_format };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = 1, .pVertexAttributeDescriptions = &attribute };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = topology };
    const VkPipelineRasterizationStateStreamCreateInfoEXT stream = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .pNext = geometry_streams ? &stream : NULL,
        .rasterizerDiscardEnable = discard, .lineWidth = 1 };
    const VkViewport viewport = { .width = attachments ? CAPTURE_WIDTH : 1,
        .height = attachments ? CAPTURE_HEIGHT : 1, .maxDepth = 1 };
    const VkRect2D scissor = { .extent = { attachments ? CAPTURE_WIDTH : 1, attachments ? CAPTURE_HEIGHT : 1 } };
    const VkPipelineViewportStateCreateInfo view = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor };
    const VkPipelineMultisampleStateCreateInfo samples = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineColorBlendAttachmentState color = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
        VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT };
    const VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = attachments ? 1 : 0, .pAttachments = attachments ? &color : NULL };
    const VkPipelineDepthStencilStateCreateInfo depth = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_ALWAYS };
    const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = attachments ? 1 : 0, .pColorAttachmentFormats = attachments ? &color_format : NULL,
        .depthAttachmentFormat = attachments ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED };
    const VkDynamicState stride = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;
    const VkPipelineDynamicStateCreateInfo dynamic = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 1, .pDynamicStates = &stride };
    const VkGraphicsPipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = pass ? NULL : &rendering,
        .stageCount = 1 + !!gs + !!fs, .pStages = stages, .pVertexInputState = &input,
        .pInputAssemblyState = &assembly, .pRasterizationState = &raster, .pViewportState = &view,
        .pDynamicState = dynamic_stride ? &dynamic : NULL,
        .pMultisampleState = &samples, .pColorBlendState = &blend, .pDepthStencilState = fs ? &depth : NULL,
        .renderPass = pass, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &pipeline), "graphics-pipeline");
    return pipeline;
}

enum { STREAM_VERTEX_COUNT = 2601, STREAM_WORKGROUP = 64, STREAM_SLOT_COUNT = VN_XFB_STREAM_BUFFER_COUNT };

static VkShaderModule load_tagged_shader(VkDevice device, const char *path,
                                         uint32_t location_limit, uint32_t stride_limit,
                                         const struct vn_xfb_raster_limits *raster_limits,
                                         uint32_t stream,
                                         struct vn_xfb_scatter_control *config)
{
#ifdef WINETONG_VENUS_LOWER
    const VkShaderModuleCreateInfo original = read_shader(path);
    VkShaderModuleCreateInfo tagged;
    struct vn_xfb_stream_layout layout;
    const VkResult result = stream == UINT32_MAX ?
        vn_xfb_lower_point_streams(&original, "main", location_limit, stride_limit, raster_limits, &tagged, &layout) :
        vn_xfb_lower_point_stream(&original, "main", location_limit, stride_limit, stream, &tagged, &layout);
    check(result, "lower-geometry-streams");
    free((void *)original.pCode);
    VkShaderModule shader;
    check(vkCreateShaderModule(device, &tagged, NULL, &shader), "tagged-shader-module");
    free((void *)tagged.pCode);
    config->record_words = layout.record_words;
    config->field_count = layout.field_count;
    for (uint32_t i = 0; i < STREAM_SLOT_COUNT; ++i) {
        config->slots[i].stream = layout.buffers[i].stream;
        config->slots[i].stride = layout.buffers[i].stride_words;
    }
    memcpy(config->fields, layout.fields, layout.field_count * sizeof(*layout.fields));
    printf("WINETONG_XFB_LOWERED record_words=%u fields=%u\n", config->record_words, config->field_count);
    return shader;
#else
    (void)device;
    (void)path;
    (void)location_limit;
    (void)stride_limit;
    (void)raster_limits;
    (void)stream;
    (void)config;
    require(false, "build-with-WINETONG_VENUS_SOURCE");
    return VK_NULL_HANDLE;
#endif
}

struct scatter_pipeline {
    VkDescriptorSetLayout descriptors;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkPipelineLayout layout;
    VkPipeline pipeline;
};

static struct scatter_pipeline create_scatter(VkDevice device, const char *path, const VkBuffer buffers[8])
{
    struct scatter_pipeline scatter;
    VkDescriptorSetLayoutBinding bindings[8];
    for (uint32_t i = 0; i < 8; ++i)
        bindings[i] = (VkDescriptorSetLayoutBinding) { .binding = i, .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    const VkDescriptorSetLayoutCreateInfo descriptors = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 8, .pBindings = bindings };
    check(vkCreateDescriptorSetLayout(device, &descriptors, NULL, &scatter.descriptors), "scatter-descriptor-layout");
    const VkDescriptorPoolSize size = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 8 };
    const VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size };
    check(vkCreateDescriptorPool(device, &pool, NULL, &scatter.pool), "scatter-descriptor-pool");
    const VkDescriptorSetAllocateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = scatter.pool, .descriptorSetCount = 1, .pSetLayouts = &scatter.descriptors };
    check(vkAllocateDescriptorSets(device, &set, &scatter.set), "scatter-descriptor-set");
    VkDescriptorBufferInfo infos[8];
    VkWriteDescriptorSet writes[8];
    for (uint32_t i = 0; i < 8; ++i) {
        infos[i] = (VkDescriptorBufferInfo) { .buffer = buffers[i], .range = VK_WHOLE_SIZE };
        writes[i] = (VkWriteDescriptorSet) { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = scatter.set, .dstBinding = i, .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &infos[i] };
    }
    vkUpdateDescriptorSets(device, 8, writes, 0, NULL);
    const VkPushConstantRange phase = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &scatter.descriptors, .pushConstantRangeCount = 1, .pPushConstantRanges = &phase };
    check(vkCreatePipelineLayout(device, &layout, NULL, &scatter.layout), "scatter-pipeline-layout");
    VkShaderModule shader = load_shader(device, path);
    const VkComputePipelineCreateInfo pipeline = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" }, .layout = scatter.layout };
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, NULL, &scatter.pipeline), "scatter-pipeline");
    vkDestroyShaderModule(device, shader, NULL);
    return scatter;
}

static void record_scatter(VkCommandBuffer cmd, const struct scatter_pipeline *scatter, uint32_t groups)
{
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, scatter->pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, scatter->layout, 0, 1, &scatter->set, 0, NULL);
    for (uint32_t phase = 0; phase < 3; ++phase) {
        vkCmdPushConstants(cmd, scatter->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(phase), &phase);
        vkCmdDispatch(cmd, phase == 1 ? 1 : groups, 1, 1);
        if (phase != 2) {
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 1, &barrier, 0, NULL, 0, NULL);
        }
    }
}

static void destroy_scatter(VkDevice device, const struct scatter_pipeline *scatter)
{
    vkDestroyPipeline(device, scatter->pipeline, NULL);
    vkDestroyPipelineLayout(device, scatter->layout, NULL);
    vkDestroyDescriptorPool(device, scatter->pool, NULL);
    vkDestroyDescriptorSetLayout(device, scatter->descriptors, NULL);
}

struct multistream_context {
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    VkRenderPass pass;
    VkFramebuffer framebuffer;
    VkPipeline pipeline;
    VkPipeline native_pipeline;
    VkQueryPool queries;
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind;
    PFN_vkCmdBeginTransformFeedbackEXT begin;
    PFN_vkCmdEndTransformFeedbackEXT end;
    PFN_vkCmdBeginQueryIndexedEXT begin_query;
    PFN_vkCmdEndQueryIndexedEXT end_query;
};

enum { STREAM_SPLIT_A = 600, STREAM_SPLIT_B = 1300, STREAM_COUNTER_WORDS = 64,
       STREAM_QUERY_COUNT = 6, STREAM_NATIVE_VERTICES = 3 };

struct copied_stream_queries {
    uint64_t wide[STREAM_QUERY_COUNT][4];
    uint32_t narrow[STREAM_QUERY_COUNT][4];
    uint32_t narrow_without_availability[STREAM_QUERY_COUNT][4];
};

static const VkDeviceSize stream_counter_offsets[][STREAM_SLOT_COUNT] = {
    { 8, 24, 40, 56 }, { 72, 88, 104, 120 },
    { 136, 152, 168, 184 }, { 200, 216, 232, 248 },
};

static void next_capture_rendering(VkCommandBuffer cmd, const VkRenderingInfo *render)
{
    vkCmdEndRendering(cmd);
    const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT,
        .dstAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                         VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
    attachment_reload_barrier(cmd, render);
    vkCmdBeginRendering(cmd, render);
}

static void record_resumed_multistream(const struct multistream_context *ctx, VkCommandBuffer cmd,
                                       const VkRenderingInfo *render, VkBuffer counter, VkBuffer index,
                                       uint32_t split_b)
{
    const VkBuffer initial[] = { VK_NULL_HANDLE, counter, counter, counter };
    const VkBuffer all[] = { counter, counter, counter, counter };
    vkCmdBindIndexBuffer(cmd, index, 0, VK_INDEX_TYPE_UINT32);
    ctx->begin(cmd, 0, STREAM_SLOT_COUNT, initial, stream_counter_offsets[0]);
    ctx->begin_query(cmd, ctx->queries, 0, 0, 0);
    ctx->begin_query(cmd, ctx->queries, 1, 0, 1);
    vkCmdDraw(cmd, STREAM_SPLIT_A, 1, 0, 0);
    ctx->end_query(cmd, ctx->queries, 1, 1);
    vkCmdDrawIndexed(cmd, split_b - STREAM_SPLIT_A, 1, STREAM_SPLIT_A, 0, 0);
    ctx->end_query(cmd, ctx->queries, 0, 0);
    ctx->end(cmd, 0, STREAM_SLOT_COUNT, all, stream_counter_offsets[1]);

    next_capture_rendering(cmd, render);
    vkCmdBeginQuery(cmd, ctx->queries, 2, 0);
    ctx->begin(cmd, 0, STREAM_SLOT_COUNT, all, stream_counter_offsets[1]);
    ctx->begin_query(cmd, ctx->queries, 3, 0, 1);
    vkCmdDraw(cmd, STREAM_VERTEX_COUNT - split_b, 1, split_b, 0);
    ctx->end_query(cmd, ctx->queries, 3, 1);
    ctx->end(cmd, 0, STREAM_SLOT_COUNT, all, stream_counter_offsets[2]);
    vkCmdEndQuery(cmd, ctx->queries, 2);

    /* Empty capture and a counter update beginning at a nonzero slot. */
    next_capture_rendering(cmd, render);
    ctx->begin(cmd, 1, STREAM_SLOT_COUNT - 1, all + 1, stream_counter_offsets[2] + 1);
    vkCmdBeginQuery(cmd, ctx->queries, 4, 0);
    ctx->begin_query(cmd, ctx->queries, 5, 0, 1);
    vkCmdEndQuery(cmd, ctx->queries, 4);
    ctx->end_query(cmd, ctx->queries, 5, 1);
    ctx->end(cmd, 1, STREAM_SLOT_COUNT - 1, all + 1, stream_counter_offsets[3] + 1);
}

static void record_native_query(const struct multistream_context *ctx, VkCommandBuffer cmd,
                                const VkRenderingInfo *render, VkBuffer output)
{
    const VkDeviceSize zero = 0;
    const VkDeviceSize size = STREAM_NATIVE_VERTICES * sizeof(uint32_t) * 4;
    vkCmdResetQueryPool(cmd, ctx->queries, 4, 1);
    vkCmdBeginRendering(cmd, render);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ctx->native_pipeline);
    ctx->bind(cmd, 0, 1, &output, &zero, &size);
    vkCmdBeginQuery(cmd, ctx->queries, 4, 0);
    ctx->begin(cmd, 0, 0, NULL, NULL);
    vkCmdDraw(cmd, STREAM_NATIVE_VERTICES, 1, 0, 0);
    ctx->end(cmd, 0, 0, NULL, NULL);
    vkCmdEndQuery(cmd, ctx->queries, 4);
    vkCmdEndRendering(cmd);
}

static bool check_resumed_queries(const struct multistream_context *ctx,
                                  const uint64_t (*expected)[3], const struct copied_stream_queries *copied)
{
    uint64_t host[STREAM_QUERY_COUNT][3] = { 0 };
    uint32_t small[STREAM_QUERY_COUNT][3] = { 0 };
    check(vkGetQueryPoolResults(ctx->device, ctx->queries, 0, STREAM_QUERY_COUNT,
                                sizeof(host), host, sizeof(host[0]), VK_QUERY_RESULT_64_BIT |
                                VK_QUERY_RESULT_WITH_AVAILABILITY_BIT), "stream-host-queries");
    check(vkGetQueryPoolResults(ctx->device, ctx->queries, 0, STREAM_QUERY_COUNT,
                                sizeof(small), small, sizeof(small[0]),
                                VK_QUERY_RESULT_WITH_AVAILABILITY_BIT), "stream-host-queries-32");
    bool match = true;
    for (uint32_t q = 0; q < STREAM_QUERY_COUNT; ++q) {
        const uint32_t *narrow = copied->narrow[q];
        const uint32_t *counts_only = copied->narrow_without_availability[q];
        const bool row = host[q][0] == expected[q][0] && host[q][1] == expected[q][1] && host[q][2] != 0 &&
            copied->wide[q][0] == expected[q][0] && copied->wide[q][1] == expected[q][1] && copied->wide[q][2] != 0 &&
            small[q][0] == expected[q][0] && small[q][1] == expected[q][1] &&
            small[q][2] != 0 && copied->wide[q][3] == UINT64_C(0x7b7b7b7b7b7b7b7b) &&
            narrow[0] == small[q][0] && narrow[1] == small[q][1] && narrow[2] != 0 && narrow[3] == 0x7b7b7b7b &&
            counts_only[0] == small[q][0] && counts_only[1] == small[q][1] &&
            counts_only[2] == 0x7b7b7b7b && counts_only[3] == 0x7b7b7b7b;
        printf("WINETONG_XFB_QUERY query=%u written=%llu needed=%llu available=%llu match=%d\n",
               q, (unsigned long long)host[q][0], (unsigned long long)host[q][1],
               (unsigned long long)host[q][2], row);
        match &= row;
    }

    vkResetQueryPool(ctx->device, ctx->queries, 5, 1);
    uint32_t reset[] = { 0x15151515, 0x15151515, 0x15151515 };
    VkResult status = vkGetQueryPoolResults(ctx->device, ctx->queries, 5, 1, sizeof(reset),
                                            reset, 0, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    match &= status == VK_NOT_READY && reset[0] == 0x15151515 && reset[1] == 0x15151515 && reset[2] == 0;
    printf("WINETONG_XFB_QUERIES match=%d\n", match);
    return match;
}

static int run_multistream(const struct multistream_context *ctx, const char *compute_path,
                           struct vn_xfb_scatter_control config, VkPrimitiveTopology topology,
                           bool attachments, bool rasterizes, bool dynamic_stride)
{
    const bool driver = !strcmp(compute_path, "driver");
    const bool tagged = !driver && strcmp(compute_path, "-") != 0;
    const bool query = !driver && !tagged;
    const bool dynamic = ctx->pass == VK_NULL_HANDLE;
    const bool limited = getenv("WINETONG_VK_XFB_LIMITED") != NULL;
    /* The triangle variant splits only between complete primitives. */
    const uint32_t split_b = topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ?
        STREAM_SPLIT_B - STREAM_SPLIT_B % 3 : STREAM_SPLIT_B;
    const VkDevice device = ctx->device;
    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkBufferUsageFlags xfb = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    const struct vn_xfb_scatter_slot targets[] = {
        { .stream = 0, .stride = 6, .base_word = 5, .byte_range = 24 * (limited ? 3200 : 3600) },
        { .stream = 1, .stride = 6, .base_word = 9, .byte_range = 24 * (limited ? 1290 : 1500) },
        { .stream = 0, .stride = 4, .base_word = 13, .byte_range = 16 * (limited ? 3300 : 3500) },
        { .stream = 1, .stride = 4, .base_word = 17, .byte_range = 16 * (limited ? 1200 : 1400) },
    };
    const uint32_t seed[] = { 0, 8, 16, 4 };
    config.record_capacity = STREAM_VERTEX_COUNT * 3;
    config.group_count = (config.record_capacity + STREAM_WORKGROUP - 1) / STREAM_WORKGROUP;
    VkDeviceSize offsets[STREAM_SLOT_COUNT];
    struct buffer outputs[STREAM_SLOT_COUNT];
    VkBuffer handles[STREAM_SLOT_COUNT];
    VkDeviceSize sizes[STREAM_SLOT_COUNT];
    size_t allocations[STREAM_SLOT_COUNT];
    uint32_t *expected[STREAM_SLOT_COUNT];
    uint32_t limits[2] = { UINT32_MAX, UINT32_MAX };
    for (unsigned int i = 0; i < STREAM_SLOT_COUNT; ++i) {
        const struct vn_xfb_scatter_slot *slot = &targets[i];
        if (tagged) {
            require(config.slots[i].stream == slot->stream && config.slots[i].stride == slot->stride,
                    "lowered-output-layout");
            config.slots[i].base_word = slot->base_word;
            config.slots[i].byte_range = slot->byte_range;
        }
        offsets[i] = sizeof(uint32_t) * slot->base_word;
        sizes[i] = slot->byte_range;
        allocations[i] = offsets[i] + sizes[i] + 32;
        outputs[i] = create_buffer(ctx->physical, device, allocations[i], tagged ? storage : xfb);
        handles[i] = outputs[i].handle;
        memset(outputs[i].data, 0x7b, allocations[i]);
        expected[i] = malloc(allocations[i]);
        require(expected[i] != NULL, "expected-multistream-output");
        memset(expected[i], 0x7b, allocations[i]);
        const uint32_t capacity = (slot->byte_range - (driver ? seed[i] : 0)) / (4 * slot->stride);
        if (limits[slot->stream] > capacity)
            limits[slot->stream] = capacity;
    }

    const struct buffer input = create_buffer(ctx->physical, device, STREAM_VERTEX_COUNT * 4 * sizeof(uint32_t),
                                              VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    uint32_t (*input_data)[4] = input.data;
    uint32_t needed[2] = { 0 };
    uint32_t first_needed[2] = { 0 };
    uint32_t first_draw_needed = 0;
    for (uint32_t i = 0; i < STREAM_VERTEX_COUNT; ++i) {
        const uint32_t vertex[] = { i, i * 11, i ^ 0x1234, 0xabcdef };
        memcpy(input_data[i], vertex, sizeof(vertex));
        for (uint32_t emission = 0; emission < 3; ++emission) {
            if ((emission == 1 && !(i & 1)) || (emission == 2 && i % 3))
                continue;
            const uint32_t stream = emission == 1;
            const uint32_t rank = needed[stream]++;
            if (i < split_b)
                ++first_needed[stream];
            if (i < STREAM_SPLIT_A && stream == 1)
                ++first_draw_needed;
            if (rank >= limits[stream])
                continue;
            const uint32_t payload[] = { i + emission * 10000, vertex[1] + stream * 31,
                vertex[2] + emission, vertex[3] };
            const uint32_t key[] = { i, (stream << 16) | emission };
            const struct vn_xfb_scatter_slot *payload_slot = &targets[stream];
            const struct vn_xfb_scatter_slot *key_slot = &targets[2 + stream];
            memcpy(expected[stream] + payload_slot->base_word + (driver ? seed[stream] / 4 : 0) +
                   rank * payload_slot->stride + 1,
                   payload, sizeof(payload));
            uint32_t *key_out = expected[2 + stream] + key_slot->base_word +
                (driver ? seed[2 + stream] / 4 : 0) + rank * key_slot->stride;
            key_out[0] = key[0];
            key_out[2] = key[1];
        }
    }

    struct buffer records = { 0 }, counter = { 0 }, work = { 0 }, control = { 0 }, index = { 0 };
    struct buffer copied_queries = { 0 }, native_capture = { 0 };
    uint32_t counter_expected[STREAM_COUNTER_WORDS];
    struct scatter_pipeline scatter = { 0 };
    const VkDeviceSize record_bytes = sizeof(uint32_t) * config.record_words * config.record_capacity;
    if (tagged) {
        records = create_buffer(ctx->physical, device, record_bytes, xfb | storage);
        counter = create_buffer(ctx->physical, device, sizeof(uint32_t),
            VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT | storage);
        work = create_buffer(ctx->physical, device, sizeof(uint32_t) * (config.record_capacity + config.group_count * 4), storage);
        control = create_buffer(ctx->physical, device, sizeof(config), storage);
        memcpy(control.data, &config, sizeof(config));
        *(uint32_t *)counter.data = 0;
        const VkBuffer descriptors[] = { records.handle, counter.handle, work.handle, control.handle,
            handles[0], handles[1], handles[2], handles[3] };
        scatter = create_scatter(device, compute_path, descriptors);
    } else if (driver) {
        counter = create_buffer(ctx->physical, device, sizeof(counter_expected),
            VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
        index = create_buffer(ctx->physical, device, STREAM_VERTEX_COUNT * sizeof(uint32_t),
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        copied_queries = create_buffer(ctx->physical, device, sizeof(struct copied_stream_queries),
                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        memset(copied_queries.data, 0x7b, sizeof(struct copied_stream_queries));
        native_capture = create_buffer(ctx->physical, device, STREAM_NATIVE_VERTICES * sizeof(uint32_t) * 4, xfb);
        for (uint32_t i = 0; i < STREAM_VERTEX_COUNT; ++i)
            ((uint32_t *)index.data)[i] = i;
        memset(counter.data, 0x7b, sizeof(counter_expected));
        for (uint32_t i = 1; i < STREAM_SLOT_COUNT; ++i)
            ((uint32_t *)counter.data)[stream_counter_offsets[0][i] / 4] = seed[i];
        memcpy(counter_expected, counter.data, sizeof(counter_expected));
        for (uint32_t i = 0; i < STREAM_SLOT_COUNT; ++i) {
            const struct vn_xfb_scatter_slot *slot = &targets[i];
            const uint32_t cap = limits[slot->stream];
            const uint32_t before = first_needed[slot->stream] < cap ? first_needed[slot->stream] : cap;
            const uint32_t after = needed[slot->stream] < cap ? needed[slot->stream] : cap;
            const uint32_t final_bytes = seed[i] + 4 * after * slot->stride;
            counter_expected[stream_counter_offsets[1][i] / 4] = seed[i] + 4 * before * slot->stride;
            counter_expected[stream_counter_offsets[2][i] / 4] = final_bytes;
            if (i)
                counter_expected[stream_counter_offsets[3][i] / 4] = final_bytes;
        }
    } else if (query) {
        require(ctx->queries != VK_NULL_HANDLE, "multistream-queries");
    }

    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = ctx->family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "multistream-command-pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "multistream-command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &begin), "multistream-begin");
    if (driver || query)
        vkCmdResetQueryPool(cmd, ctx->queries, 0, driver ? STREAM_QUERY_COUNT : 2);
    const VkRenderPassBeginInfo render = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = ctx->pass, .framebuffer = ctx->framebuffer, .renderArea.extent = { 1, 1 } };
    struct capture_image images[2];
    struct buffer attachment_readback;
    VkRenderingAttachmentInfo color, depth;
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = { .extent = { attachments ? CAPTURE_WIDTH : 1, attachments ? CAPTURE_HEIGHT : 1 } },
        .layerCount = 1 };
    if (attachments) {
        images[0] = create_capture_image(device, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);
        images[1] = create_capture_image(device, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT);
        attachment_readback = create_buffer(ctx->physical, device, CAPTURE_PIXELS * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        capture_image_layout(cmd, images, false);
        color = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = images[0].view, .imageLayout = images[0].layout,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.color.float32 = { 0, 0, 1, 1 } };
        depth = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = images[1].view, .imageLayout = images[1].layout,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.depthStencil.depth = .625f };
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
        rendering.pDepthAttachment = &depth;
    }
    if (dynamic)
        vkCmdBeginRendering(cmd, &rendering);
    else
        vkCmdBeginRenderPass(cmd, &render, VK_SUBPASS_CONTENTS_INLINE);
    if (attachments) {
        clear_capture_pixel(cmd, 0);
        color.loadOp = depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ctx->pipeline);
    const VkDeviceSize zero = 0;
    if (dynamic_stride) {
        const VkDeviceSize stride = sizeof(vertices[0]);
        vkCmdBindVertexBuffers2(cmd, 0, 1, &input.handle, &zero, NULL, &stride);
    } else {
        vkCmdBindVertexBuffers(cmd, 0, 1, &input.handle, &zero);
    }
    if (tagged) {
        ctx->bind(cmd, 0, 1, &records.handle, &zero, &record_bytes);
    } else {
        ctx->bind(cmd, 0, STREAM_SLOT_COUNT, handles, offsets, sizes);
        if (query)
            for (uint32_t stream = 0; stream < 2; ++stream)
                ctx->begin_query(cmd, ctx->queries, stream, 0, stream);
    }
    if (driver) {
        record_resumed_multistream(ctx, cmd, &rendering, counter.handle, index.handle, split_b);
    } else {
        ctx->begin(cmd, 0, 0, NULL, NULL);
        vkCmdDraw(cmd, STREAM_VERTEX_COUNT, 1, 0, 0);
        ctx->end(cmd, 0, tagged ? 1 : 0, tagged ? &counter.handle : NULL, tagged ? &zero : NULL);
    }
    if (query)
        for (uint32_t stream = 0; stream < 2; ++stream)
            ctx->end_query(cmd, ctx->queries, stream, stream);
    if (attachments)
        clear_capture_pixel(cmd, 1);
    if (dynamic)
        vkCmdEndRendering(cmd);
    else
        vkCmdEndRenderPass(cmd);
    if (driver) {
        const VkRenderingInfo without_attachments = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea.extent = { 1, 1 }, .layerCount = 1 };
        if (!rasterizes)
            attachment_reload_barrier(cmd, &rendering);
        record_native_query(ctx, cmd, rasterizes ? &without_attachments : &rendering, native_capture.handle);
        vkCmdCopyQueryPoolResults(cmd, ctx->queries, 0, STREAM_QUERY_COUNT, copied_queries.handle,
                                  offsetof(struct copied_stream_queries, wide), 4 * sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT |
                                  VK_QUERY_RESULT_WAIT_BIT);
        vkCmdCopyQueryPoolResults(cmd, ctx->queries, 0, STREAM_QUERY_COUNT, copied_queries.handle,
                                  offsetof(struct copied_stream_queries, narrow), 4 * sizeof(uint32_t),
                                  VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | VK_QUERY_RESULT_WAIT_BIT);
        vkCmdCopyQueryPoolResults(cmd, ctx->queries, 0, STREAM_QUERY_COUNT, copied_queries.handle,
                                  offsetof(struct copied_stream_queries, narrow_without_availability),
                                  4 * sizeof(uint32_t), VK_QUERY_RESULT_WAIT_BIT);
    }
    if (attachments)
        copy_capture_images(cmd, images, attachment_readback.handle);
    if (tagged)
        record_scatter(cmd, &scatter, config.group_count);
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT | VK_ACCESS_TRANSFER_WRITE_BIT |
                         (tagged ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT),
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                         (tagged ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : 0),
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    if (rasterizes) puts("WINETONG_XFB_RASTER recorded");
    check(vkEndCommandBuffer(cmd), "multistream-end");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(ctx->queue, 1, &submit, VK_NULL_HANDLE), "multistream-submit");
    if (rasterizes) puts("WINETONG_XFB_RASTER submitted");
    check(vkQueueWaitIdle(ctx->queue), "multistream-wait");

    uint64_t counts[2][2];
    bool match = true;
    if (tagged) {
        const struct vn_xfb_scatter_control *result = control.data;
        for (unsigned int i = 0; i < 2; ++i) {
            counts[i][0] = result->written[i];
            counts[i][1] = result->needed[i];
        }
        const uint32_t captured_bytes = *(const uint32_t *)counter.data;
        match = captured_bytes == (needed[0] + needed[1]) * config.record_words * sizeof(uint32_t);
        match &= result->needed[2] == 0 && result->needed[3] == 0 &&
                 result->written[2] == 0 && result->written[3] == 0;
        printf("WINETONG_XFB_RECORDS bytes=%u groups=%u match=%d\n", captured_bytes, config.group_count, match);
    } else if (driver) {
        const uint32_t *actual = counter.data;
        match = !memcmp(actual, counter_expected, sizeof(counter_expected));
        for (uint32_t i = 0; i < STREAM_SLOT_COUNT; ++i) {
            const uint32_t offset = stream_counter_offsets[2][i] / 4;
            printf("WINETONG_XFB_COUNTER slot=%u bytes=%u expected=%u\n",
                   i, actual[offset], counter_expected[offset]);
        }
        printf("WINETONG_XFB_COUNTERS match=%d\n", match);
        const uint32_t first0 = first_needed[0] < limits[0] ? first_needed[0] : limits[0];
        const uint32_t first1 = first_needed[1] < limits[1] ? first_needed[1] : limits[1];
        const uint32_t whole0 = needed[0] < limits[0] ? needed[0] : limits[0];
        const uint32_t whole1 = needed[1] < limits[1] ? needed[1] : limits[1];
        const uint64_t values[STREAM_QUERY_COUNT][3] = {
            { first0, first_needed[0], 1 }, { first_draw_needed, first_draw_needed, 1 },
            { whole0 - first0, needed[0] - first_needed[0], 1 },
            { whole1 - first1, needed[1] - first_needed[1], 1 },
            { STREAM_NATIVE_VERTICES, STREAM_NATIVE_VERTICES, 1 }, { 0, 0, 1 },
        };
        match &= check_resumed_queries(ctx, values, copied_queries.data);
        destroy_buffer(device, native_capture);
        destroy_buffer(device, copied_queries);
        destroy_buffer(device, index);
        destroy_buffer(device, counter);
    } else if (query) {
        check(vkGetQueryPoolResults(device, ctx->queries, 0, 2, sizeof(counts), counts, sizeof(counts[0]),
                                    VK_QUERY_RESULT_64_BIT), "multistream-counts");
    }
    for (unsigned int i = 0; i < 2 && !driver; ++i) {
        const uint32_t written = needed[i] < limits[i] ? needed[i] : limits[i];
        printf("WINETONG_XFB_STREAM stream=%u written=%llu needed=%llu expected=%u,%u\n",
               i, (unsigned long long)counts[i][0], (unsigned long long)counts[i][1], written, needed[i]);
        match &= counts[i][0] == written && counts[i][1] == needed[i];
    }
    for (unsigned int i = 0; i < STREAM_SLOT_COUNT; ++i) {
        const bool slot_match = !memcmp(outputs[i].data, expected[i], allocations[i]);
        printf("WINETONG_XFB_SLOT slot=%u bytes=%zu match=%d\n", i, allocations[i], slot_match);
        match &= slot_match;
        free(expected[i]);
        destroy_buffer(device, outputs[i]);
    }
    if (attachments) {
        match &= check_capture_images(&attachment_readback, rasterizes);
        destroy_buffer(device, attachment_readback);
        for (uint32_t i = 0; i < 2; ++i)
            destroy_capture_image(device, images[i]);
    }
    if (tagged) {
        destroy_scatter(device, &scatter);
        destroy_buffer(device, control);
        destroy_buffer(device, work);
        destroy_buffer(device, counter);
        destroy_buffer(device, records);
    }
    destroy_buffer(device, input);
    vkDestroyCommandPool(device, pool, NULL);
    printf("WINETONG_XFB_MULTISTREAM mode=%s limited=%d match=%d\n",
           driver ? "driver" : tagged ? "tagged" : "native", limited, match);
    return !match;
}

enum { REPLAY_DRAWS = 2, REPLAY_STREAMS = 2, REPLAY_QUERIES = REPLAY_DRAWS * REPLAY_STREAMS, PACKED_RECORD_WORDS = 8 };

struct packed_capture {
    struct buffer records, counter, work, control;
    struct scatter_pipeline scatter;
    VkDeviceSize bytes;
    uint32_t groups;
};

static struct packed_capture create_packed_capture(const struct multistream_context *ctx,
        const struct vn_xfb_scatter_control *layout, const VkBuffer outputs[STREAM_SLOT_COUNT], const char *shader)
{
    const VkDevice device = ctx->device;
    const VkPhysicalDevice physical = ctx->physical;
    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    struct packed_capture capture = {
        .bytes = layout->record_words * sizeof(uint32_t) * layout->record_capacity,
        .groups = layout->group_count,
    };
    capture.records = create_buffer(physical, device, capture.bytes,
                                    storage | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
    capture.counter = create_buffer(physical, device, sizeof(uint32_t),
                                    storage | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
    capture.work = create_buffer(physical, device, (layout->record_capacity + 4 * capture.groups) * sizeof(uint32_t),
                                 storage);
    capture.control = create_buffer(physical, device, sizeof(*layout),
                                    storage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    memcpy(capture.control.data, layout, sizeof(*layout));
    const VkBuffer descriptors[] = { capture.records.handle, capture.counter.handle,
        capture.work.handle, capture.control.handle, outputs[0], outputs[1], outputs[2], outputs[3] };
    capture.scatter = create_scatter(device, shader, descriptors);
    return capture;
}

static void record_packed_scatter(VkCommandBuffer cmd, VkQueryPool queries, uint32_t query,
                                  const struct packed_capture *capture, const struct packed_capture *previous)
{
    if (previous) {
        const VkBufferCopy history[] = {
            { offsetof(struct vn_xfb_scatter_control, next_bytes), offsetof(struct vn_xfb_scatter_control, start_bytes),
              sizeof(((struct vn_xfb_scatter_control *)0)->start_bytes) },
            { offsetof(struct vn_xfb_scatter_control, queries), offsetof(struct vn_xfb_scatter_control, queries),
              sizeof(((struct vn_xfb_scatter_control *)0)->queries) },
        };
        vkCmdCopyBuffer(cmd, previous->control.handle, capture->control.handle, 2, history);
    }
    vkCmdCopyQueryPoolResults(cmd, queries, query, 1, capture->control.handle,
                              offsetof(struct vn_xfb_scatter_control, needed), 2 * sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    const VkMemoryBarrier to_scatter = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &to_scatter, 0, NULL, 0, NULL);
    record_scatter(cmd, &capture->scatter, capture->groups);
    const VkMemoryBarrier from_scatter = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &from_scatter, 0, NULL, 0, NULL);
}

struct argument_writer {
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkPipelineLayout layout;
    VkPipeline pipeline;
};

static struct argument_writer record_replay_arguments(VkDevice device, VkCommandBuffer cmd,
                                                       VkBuffer arguments, const char *path)
{
    struct argument_writer writer;
    const VkDescriptorSetLayoutBinding binding = { .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    const VkDescriptorSetLayoutCreateInfo set_layout = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding };
    check(vkCreateDescriptorSetLayout(device, &set_layout, NULL, &writer.set_layout), "arguments-set-layout");
    const VkDescriptorPoolSize storage = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    const VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &storage };
    check(vkCreateDescriptorPool(device, &pool, NULL, &writer.pool), "arguments-descriptor-pool");
    const VkDescriptorSetAllocateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = writer.pool, .descriptorSetCount = 1, .pSetLayouts = &writer.set_layout };
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(device, &set_info, &set), "arguments-descriptor-set");
    const VkDescriptorBufferInfo buffer = { .buffer = arguments, .range = VK_WHOLE_SIZE };
    const VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffer };
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    const VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &writer.set_layout };
    check(vkCreatePipelineLayout(device, &layout, NULL, &writer.layout), "arguments-pipeline-layout");
    const VkShaderModule shader = load_shader(device, path);
    const VkComputePipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" }, .layout = writer.layout };
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &writer.pipeline), "arguments-pipeline");
    vkDestroyShaderModule(device, shader, NULL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, writer.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, writer.layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(cmd, 1, 1, 1);
    const VkMemoryBarrier dependency = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         0, 1, &dependency, 0, NULL, 0, NULL);
    return writer;
}

static int run_indirect_sequence(const struct multistream_context *ctx, const char *compute_path,
                                 const char *mode, const char *profile, uint32_t stream_count,
                                 bool dynamic_stride, bool raster, const VkPhysicalDeviceLimits *limits)
{
    enum { streams = 2, records = 6, words = 4 };
    const bool merged = !strcmp(mode, "merged");
    const bool two = !strcmp(mode, "without-empty");
    const bool three = !strcmp(mode, "three-nonempty");
    require(merged || two || three || !strcmp(mode, "split"), "sequence-mode");
    const bool full = !strcmp(profile, "dxvk");
    const bool render_limits = full || !strcmp(profile, "render-limits");
    const bool use_counters = raster || full || !strcmp(profile, "counters");
    require(render_limits || use_counters || dynamic_stride || !strcmp(profile, "default"), "sequence-profile");
    const VkDevice device = ctx->device;
    const VkDeviceSize zero = 0, prefix = 4 * sizeof(uint32_t);
    const uint32_t inputs[][words] = { { 1, 2, 3, 4 }, { 5, 6, 7, 8 }, { 9, 10, 11, 12 } };
    const struct buffer vertices = create_buffer(ctx->physical, device, sizeof(inputs), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    memcpy(vertices.data, inputs, sizeof(inputs));
    const struct buffer args = create_buffer(ctx->physical, device, 120,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    const VkDeviceSize counter_offsets[] = { 8, 24 };
    struct buffer counters = { 0 };
    VkBuffer counter_buffers[streams];
    if (use_counters) {
        counters = create_buffer(ctx->physical, device, 32, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT |
                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        memset(counters.data, 0, 32);
        for (uint32_t stream = 0; stream < stream_count; ++stream)
            counter_buffers[stream] = counters.handle;
    }
    VkBuffer buffers[streams];
    const VkDeviceSize offsets[] = { prefix, prefix };
    const VkDeviceSize sizes[] = { (records - 1) * sizeof(inputs[0]), (records - 1) * sizeof(inputs[0]) };
    struct buffer outputs[streams];
    uint32_t expected[streams][records][words];
    const uint32_t bias[] = { 13, 19, 23, 31 };
    for (uint32_t stream = 0; stream < stream_count; ++stream) {
        outputs[stream] = create_buffer(ctx->physical, device, sizeof(expected[stream]),
                                        VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
        memset(outputs[stream].data, 0x7b, sizeof(expected[stream]));
        buffers[stream] = outputs[stream].handle;
        memset(expected[stream], 0x7b, sizeof(expected[stream]));
        for (uint32_t i = 0; i < 3 + (uint32_t)three; ++i) {
            const uint32_t vertex = three && i ? i - 1 : i;
            for (uint32_t c = 0; c < words; ++c)
                expected[stream][i + 1][c] = inputs[vertex][c] + (stream ? bias[c] : 0);
        }
    }
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = ctx->family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "sequence-command-pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "sequence-command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &begin), "sequence-begin");
    const struct argument_writer writer = record_replay_arguments(device, cmd, args.handle, compute_path);
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent = { render_limits ? limits->maxFramebufferWidth : 1,
                              render_limits ? limits->maxFramebufferHeight : 1 },
        .layerCount = render_limits ? limits->maxFramebufferLayers : 1 };
    struct capture_image images[2];
    struct buffer pixels = { 0 };
    VkRenderingAttachmentInfo color, depth;
    if (raster) {
        images[0] = create_capture_image(device, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);
        images[1] = create_capture_image(device, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT);
        pixels = create_buffer(ctx->physical, device, CAPTURE_PIXELS * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        capture_image_layout(cmd, images, false);
        color = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = images[0].view, .imageLayout = images[0].layout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = { 0, 0, 1, 1 } };
        depth = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = images[1].view, .imageLayout = images[1].layout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.depthStencil.depth = .625f };
        rendering.renderArea.extent = (VkExtent2D) { CAPTURE_WIDTH, CAPTURE_HEIGHT };
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
        rendering.pDepthAttachment = &depth;
    }
    printf("WINETONG_XFB_SEQUENCE_LAYOUT profile=%s render=%ux%ux%u dynamic_stride=%d counters=%d\n",
           profile, rendering.renderArea.extent.width, rendering.renderArea.extent.height,
           rendering.layerCount, dynamic_stride, use_counters);
    vkCmdBeginRendering(cmd, &rendering);
    if (raster) {
        clear_capture_pixel(cmd, 0);
        clear_capture_pixel(cmd, 1);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ctx->pipeline);
    if (dynamic_stride) {
        const VkDeviceSize size = sizeof(inputs), stride = sizeof(inputs[0]);
        vkCmdBindVertexBuffers2(cmd, 0, 1, &vertices.handle, &zero, &size, &stride);
    } else {
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.handle, &zero);
    }
    ctx->bind(cmd, 0, stream_count, buffers, offsets, sizes);
    ctx->begin(cmd, 0, use_counters ? stream_count : 0,
               use_counters ? counter_buffers : NULL, use_counters ? counter_offsets : NULL);
    if (!two)
        vkCmdDrawIndirect(cmd, args.handle, three ? 104 : 64, 1, 0);
    if (merged) {
        vkCmdDrawIndirect(cmd, args.handle, 4, 2, 20);
    } else {
        vkCmdDrawIndirect(cmd, args.handle, 104, 1, 0);
        vkCmdDrawIndirect(cmd, args.handle, 24, 1, 0);
    }
    ctx->end(cmd, 0, use_counters ? stream_count : 0,
             use_counters ? counter_buffers : NULL, use_counters ? counter_offsets : NULL);
    vkCmdEndRendering(cmd);
    if (raster)
        copy_capture_images(cmd, images, pixels.handle);
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT |
                         VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT | (raster ? VK_ACCESS_TRANSFER_WRITE_BIT : 0),
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | (raster ? VK_PIPELINE_STAGE_TRANSFER_BIT : 0),
                         VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "sequence-end");
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "sequence-fence");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(ctx->queue, 1, &submit, fence), "sequence-submit");
    const VkResult result = vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000));
    printf("WINETONG_XFB_SEQUENCE_FENCE case=%s result=%d\n", mode, result);
    check(result, "sequence-wait");
    bool match = true;
    for (uint32_t stream = 0; stream < stream_count; ++stream) {
        const bool same = !memcmp(outputs[stream].data, expected[stream], sizeof(expected[stream]));
        printf("WINETONG_XFB_SEQUENCE_BYTES case=%s stream=%u match=%d\n", mode, stream, same);
        match &= same;
        if (use_counters) {
            uint32_t cursor;
            memcpy(&cursor, (const uint8_t *)counters.data + counter_offsets[stream], sizeof(cursor));
            const uint32_t wanted = (3 + (uint32_t)three) * sizeof(inputs[0]);
            printf("WINETONG_XFB_SEQUENCE_COUNTER case=%s stream=%u bytes=%u expected=%u\n",
                   mode, stream, cursor, wanted);
            match &= cursor == wanted;
        }
        destroy_buffer(device, outputs[stream]);
    }
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    if (raster) {
        match &= check_capture_images(&pixels, true);
        destroy_buffer(device, pixels);
        destroy_capture_image(device, images[1]);
        destroy_capture_image(device, images[0]);
    }
    vkDestroyPipeline(device, writer.pipeline, NULL);
    vkDestroyPipelineLayout(device, writer.layout, NULL);
    vkDestroyDescriptorPool(device, writer.pool, NULL);
    vkDestroyDescriptorSetLayout(device, writer.set_layout, NULL);
    destroy_buffer(device, args);
    destroy_buffer(device, vertices);
    if (use_counters)
        destroy_buffer(device, counters);
    return !match;
}

static int run_indirect_replay(const struct multistream_context *ctx, const char *compute_path,
                               const char *scatter_path, const struct vn_xfb_scatter_control *lowered, bool raster)
{
    const VkDevice device = ctx->device;
    const VkPhysicalDevice physical = ctx->physical;
    const bool limited = getenv("WINETONG_VK_XFB_LIMITED") != NULL;
    const bool packed = scatter_path != NULL;
    const uint32_t vertex_count = packed ? 10 : 9;
    const uint32_t strides[] = { 6, 6, 4, 4 };
    const VkDeviceSize offsets[] = { 20, 36, 52, 68 }, zero = 0;
    const uint32_t capacities[] = { 14, packed ? 6 : 5, limited ? 7 : 14, packed ? 6 : 5 };
    const uint32_t prefix[] = { 0, 8, 16, 4 };
    const size_t padding = 16;
    VkDeviceSize sizes[STREAM_SLOT_COUNT], allocations[STREAM_SLOT_COUNT];
    struct buffer outputs[STREAM_SLOT_COUNT];
    VkBuffer handles[STREAM_SLOT_COUNT];
    uint32_t expected[STREAM_SLOT_COUNT][128];
    for (uint32_t slot = 0; slot < STREAM_SLOT_COUNT; ++slot) {
        sizes[slot] = prefix[slot] + capacities[slot] * strides[slot] * sizeof(uint32_t);
        allocations[slot] = offsets[slot] + sizes[slot] + padding;
        require(allocations[slot] <= sizeof(expected[slot]), "replay-output-size");
        const VkBufferUsageFlags usage = packed ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT :
            VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
        outputs[slot] = create_buffer(physical, device, allocations[slot], usage);
        handles[slot] = outputs[slot].handle;
        memset(outputs[slot].data, 0x7b, allocations[slot]);
        memset(expected[slot], 0x7b, allocations[slot]);
    }
    const struct buffer input = create_buffer(physical, device, vertex_count * 4 * sizeof(uint32_t),
                                               VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const uint32_t indices[] = { 0, 5, 6, 7, 8, 9, 10 };
    const struct buffer index = create_buffer(physical, device, sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    memcpy(index.data, indices, sizeof(indices));
    uint32_t ranks[REPLAY_STREAMS] = { 0 };
    const uint32_t limit[] = { capacities[2], capacities[3] };
    for (uint32_t vertex = 0; vertex < vertex_count; ++vertex) {
        const uint32_t data[] = { vertex, vertex * 11, vertex ^ 0x1234, 0xabcdef };
        memcpy((uint32_t *)input.data + vertex * 4, data, sizeof(data));
        for (uint32_t emission = 0; emission < 3; ++emission) {
            if ((emission == 1 && !(vertex & 1)) || (emission == 2 && vertex % 3))
                continue;
            const uint32_t stream = emission == 1;
            const uint32_t rank = ranks[stream]++;
            if (rank >= limit[stream])
                continue;
            const uint32_t payload[] = { vertex + emission * 10000, data[1] + stream * 31,
                data[2] + emission, data[3] };
            uint32_t *values = expected[stream] + (offsets[stream] + prefix[stream]) / 4 + rank * strides[stream];
            memcpy(values + 1, payload, sizeof(payload));
            const uint32_t key_slot = stream + REPLAY_STREAMS;
            uint32_t *key = expected[key_slot] + (offsets[key_slot] + prefix[key_slot]) / 4 + rank * strides[key_slot];
            key[0] = vertex;
            key[2] = (stream << 16) | emission;
        }
    }

    struct packed_capture captures[REPLAY_DRAWS][REPLAY_STREAMS];
    if (packed) {
        for (uint32_t stream = 0; stream < REPLAY_STREAMS; ++stream) {
            const uint32_t key_slot = stream + REPLAY_STREAMS;
            const uint32_t capacity = limit[stream];
            struct vn_xfb_scatter_control layout = lowered ? lowered[stream] : (struct vn_xfb_scatter_control) {
                .record_words = PACKED_RECORD_WORDS,
                .field_count = 3,
                .fields = { { stream, 1, 1, 4 }, { key_slot, 5, 0, 1 }, { key_slot, 6, 2, 1 } },
            };
            layout.record_capacity = capacity;
            layout.group_count = (capacity + STREAM_WORKGROUP - 1) / STREAM_WORKGROUP;
            layout.query_mask = 1u << stream;
            layout.native_query_stream = stream + 1;
            memcpy(layout.start_bytes, prefix, sizeof(prefix));
            layout.slots[stream] = (struct vn_xfb_scatter_slot) { stream, strides[stream], offsets[stream] / 4, sizes[stream] };
            layout.slots[key_slot] = (struct vn_xfb_scatter_slot) { stream, strides[key_slot],
                offsets[key_slot] / 4, sizes[key_slot] };
            for (uint32_t draw = 0; draw < REPLAY_DRAWS; ++draw)
                captures[draw][stream] = create_packed_capture(ctx, &layout, handles, scatter_path);
        }
    }

    uint32_t counter_values[REPLAY_DRAWS + 1][STREAM_SLOT_COUNT];
    memcpy(counter_values[0], prefix, sizeof(prefix));
    memset(counter_values[1], 0x7b, sizeof(counter_values) - sizeof(prefix));
    const struct buffer counters = create_buffer(physical, device, sizeof(counter_values),
                                                  VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
    memcpy(counters.data, counter_values, sizeof(counter_values));
    const struct buffer args = create_buffer(physical, device, 44,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    uint64_t queries[REPLAY_QUERIES][2];
    const struct buffer copied_queries = create_buffer(physical, device, sizeof(queries), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = ctx->family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "replay-command-pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "replay-command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &begin), "replay-begin");
    const struct argument_writer writer = record_replay_arguments(device, cmd, args.handle, compute_path);
    vkCmdResetQueryPool(cmd, ctx->queries, 0, REPLAY_QUERIES);
    vkCmdBindVertexBuffers(cmd, 0, 1, &input.handle, &zero);
    vkCmdBindIndexBuffer(cmd, index.handle, 0, VK_INDEX_TYPE_UINT32);
    const VkRenderingInfo empty = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent = { 1, 1 }, .layerCount = 1 };
    const VkPipeline pipelines[] = { ctx->pipeline, ctx->native_pipeline };
    const VkMemoryBarrier resume = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
        .dstAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT };
    struct capture_image images[2];
    struct buffer pixels = { 0 };
    VkRenderingAttachmentInfo color, depth;
    VkRenderingInfo visible = empty;
    if (raster) {
        images[0] = create_capture_image(device, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);
        images[1] = create_capture_image(device, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT);
        pixels = create_buffer(physical, device, CAPTURE_PIXELS * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        capture_image_layout(cmd, images, false);
        color = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = images[0].view, .imageLayout = images[0].layout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = { 0, 0, 1, 1 } };
        depth = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = images[1].view, .imageLayout = images[1].layout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.depthStencil.depth = .625f };
        visible.renderArea.extent = (VkExtent2D) { CAPTURE_WIDTH, CAPTURE_HEIGHT };
        visible.colorAttachmentCount = 1;
        visible.pColorAttachments = &color;
        visible.pDepthAttachment = &depth;
    }
    for (uint32_t draw = 0; draw < REPLAY_DRAWS; ++draw) {
        for (uint32_t stream = 0; stream < REPLAY_STREAMS; ++stream) {
            const bool render = raster && stream == 0;
            if (draw && render)
                attachment_reload_barrier(cmd, &visible);
            vkCmdBeginRendering(cmd, render ? &visible : &empty);
            if (render)
                clear_capture_pixel(cmd, draw);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[stream]);
            const struct packed_capture *capture = packed ? &captures[draw][stream] : NULL;
            VkBuffer counter_handles[STREAM_SLOT_COUNT] = { 0 };
            VkDeviceSize start[STREAM_SLOT_COUNT] = { 0 }, end[STREAM_SLOT_COUNT] = { 0 };
            if (packed) {
                ctx->bind(cmd, 0, 1, &capture->records.handle, &zero, &capture->bytes);
                counter_handles[0] = capture->counter.handle;
            } else {
                ctx->bind(cmd, 0, STREAM_SLOT_COUNT, handles, offsets, sizes);
                for (uint32_t slot = 0; slot < STREAM_SLOT_COUNT; ++slot) {
                    if (slot % REPLAY_STREAMS == stream)
                        counter_handles[slot] = counters.handle;
                    start[slot] = (draw * STREAM_SLOT_COUNT + slot) * sizeof(uint32_t);
                    end[slot] = start[slot] + STREAM_SLOT_COUNT * sizeof(uint32_t);
                }
            }
            const uint32_t query = draw * REPLAY_STREAMS + stream;
            ctx->begin_query(cmd, ctx->queries, query, 0, 0);
            ctx->begin(cmd, 0, packed ? 0 : STREAM_SLOT_COUNT, packed ? NULL : counter_handles, packed ? NULL : start);
            if (draw)
                vkCmdDrawIndexedIndirect(cmd, args.handle, 24, 1, sizeof(VkDrawIndexedIndirectCommand));
            else
                vkCmdDrawIndirect(cmd, args.handle, 4, 1, sizeof(VkDrawIndirectCommand));
            ctx->end(cmd, 0, packed ? 1 : STREAM_SLOT_COUNT, counter_handles, end);
            ctx->end_query(cmd, ctx->queries, query, 0);
            vkCmdEndRendering(cmd);
            if (packed)
                record_packed_scatter(cmd, ctx->queries, query, capture, draw ? &captures[draw - 1][stream] : NULL);
            if (render)
                color.loadOp = depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        if (!packed)
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                                 VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, 0, 1, &resume, 0, NULL, 0, NULL);
    }
    vkCmdCopyQueryPoolResults(cmd, ctx->queries, 0, REPLAY_QUERIES, copied_queries.handle, 0, sizeof(queries[0]),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    if (raster)
        copy_capture_images(cmd, images, pixels.handle);
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT |
                         VK_ACCESS_TRANSFER_WRITE_BIT | (packed ? VK_ACCESS_SHADER_WRITE_BIT : 0),
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                         (packed ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : 0),
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "replay-end");
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "replay-fence");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(ctx->queue, 1, &submit, fence), "replay-submit");
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(30000000000)), "replay-wait");

    check(vkGetQueryPoolResults(device, ctx->queries, 0, REPLAY_QUERIES, sizeof(queries), queries, sizeof(queries[0]),
          VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "replay-queries");
    const uint64_t (*copied)[2] = copied_queries.data;
    const uint32_t needed[] = { 6, 2, packed ? 8 : 6, packed ? 3 : 2 };
    const uint32_t written[] = { 6, 2, limited ? 1 : needed[2], needed[3] };
    bool match = true;
    for (uint32_t q = 0; q < REPLAY_QUERIES; ++q) {
        const uint32_t stream = q % REPLAY_STREAMS;
        const uint32_t native_written = packed && needed[q] > limit[stream] ? limit[stream] : packed ? needed[q] : written[q];
        const bool row = queries[q][0] == native_written && queries[q][1] == needed[q] &&
                         !memcmp(queries[q], copied[q], sizeof(queries[q]));
        printf("WINETONG_XFB_REPLAY_QUERY index=%u written=%llu needed=%llu gpu=%llu,%llu match=%d\n",
               q, (unsigned long long)queries[q][0], (unsigned long long)queries[q][1],
               (unsigned long long)copied[q][0], (unsigned long long)copied[q][1], row);
        match &= row;
        if (packed) {
            const uint32_t draw = q / REPLAY_STREAMS;
            const struct packed_capture *capture = &captures[draw][stream];
            const struct vn_xfb_scatter_control *control = capture->control.data;
            const struct vn_xfb_query_value accumulated = {
                .written = { written[q] + (draw ? written[stream] : 0), 0 },
                .needed = { needed[q] + (draw ? needed[stream] : 0), 0 },
            };
            const bool scatter_match = *(const uint32_t *)capture->counter.data ==
                native_written * control->record_words * sizeof(uint32_t) &&
                control->needed[stream] == native_written && control->written[stream] == written[q] &&
                !memcmp(&control->queries[stream], &accumulated, sizeof(accumulated));
            printf("WINETONG_XFB_REPLAY_SCATTER index=%u captured=%u written=%u sum_written=%u sum_needed=%u match=%d\n",
                   q, control->needed[stream], control->written[stream], control->queries[stream].written[0],
                   control->queries[stream].needed[0], scatter_match);
            match &= scatter_match;
        }
    }
    const uint32_t (*actual_counters)[STREAM_SLOT_COUNT] = counters.data;
    for (uint32_t slot = 0; slot < STREAM_SLOT_COUNT; ++slot) {
        const uint32_t stream = slot % REPLAY_STREAMS;
        const uint32_t first = prefix[slot] + strides[slot] * 4 * written[stream];
        const uint32_t last = first + strides[slot] * 4 * written[REPLAY_STREAMS + stream];
        const bool bytes_match = !memcmp(expected[slot], outputs[slot].data, allocations[slot]);
        uint32_t actual_first = actual_counters[1][slot], actual_last = actual_counters[2][slot];
        bool prefix_match = actual_counters[0][slot] == prefix[slot];
        if (packed) {
            const struct vn_xfb_scatter_control *a = captures[0][stream].control.data;
            const struct vn_xfb_scatter_control *b = captures[1][stream].control.data;
            actual_first = a->next_bytes[slot];
            actual_last = b->next_bytes[slot];
            prefix_match = a->start_bytes[slot] == prefix[slot] && b->start_bytes[slot] == first;
        }
        const bool row = bytes_match && prefix_match && actual_first == first && actual_last == last;
        printf("WINETONG_XFB_REPLAY_SLOT slot=%u first=%u expected=%u last=%u expected=%u bytes_match=%d match=%d\n",
               slot, actual_first, first, actual_last, last, bytes_match, row);
        match &= row;
        destroy_buffer(device, outputs[slot]);
    }
    if (raster) {
        match &= check_capture_images(&pixels, true);
        destroy_buffer(device, pixels);
        for (uint32_t i = 0; i < 2; ++i)
            destroy_capture_image(device, images[i]);
    }
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    if (packed) {
        for (uint32_t draw = 0; draw < REPLAY_DRAWS; ++draw) {
            for (uint32_t stream = 0; stream < REPLAY_STREAMS; ++stream) {
                const struct packed_capture *capture = &captures[draw][stream];
                destroy_scatter(device, &capture->scatter);
                destroy_buffer(device, capture->control);
                destroy_buffer(device, capture->work);
                destroy_buffer(device, capture->counter);
                destroy_buffer(device, capture->records);
            }
        }
    }
    vkDestroyPipeline(device, writer.pipeline, NULL);
    vkDestroyPipelineLayout(device, writer.layout, NULL);
    vkDestroyDescriptorPool(device, writer.pool, NULL);
    vkDestroyDescriptorSetLayout(device, writer.set_layout, NULL);
    destroy_buffer(device, copied_queries);
    destroy_buffer(device, args);
    destroy_buffer(device, counters);
    destroy_buffer(device, index);
    destroy_buffer(device, input);
    printf("WINETONG_XFB_REPLAY limited=%d raster=%d packed=%d match=%d\n", limited, raster, packed, match);
    return !match;
}

int main(int argc, char **argv)
{
    const bool sequence = argc == 6 && !strcmp(argv[3], "indirect-sequence");
    const bool native_sequence = sequence && getenv("WINETONG_VK_XFB_SEQUENCE_NATIVE");
    const char *sequence_profile = sequence ? getenv("WINETONG_VK_XFB_SEQUENCE_PROFILE") : NULL;
    if (!sequence_profile)
        sequence_profile = "default";
    const bool replay = (argc == 6 || argc == 7) && !strcmp(argv[3], "indirect-replay");
    const bool multistream = argc == 5 && !strcmp(argv[3], "multistream") && strcmp(argv[2], "-");
    const bool index_range = argc == 5 && !strcmp(argv[2], "-") && !strcmp(argv[3], "index-range");
    if (!sequence && !replay && !multistream && !index_range && ((argc != 4 && argc != 5) ||
        (strcmp(argv[3], "discard") != 0 && strcmp(argv[3], "raster") != 0) ||
        (argc == 5 && (strcmp(argv[4], "--stream-zero") != 0 || !strcmp(argv[2], "-"))))) {
        fprintf(stderr, "usage: %s VERTEX_SPV GEOMETRY_SPV_OR_DASH discard|raster [--stream-zero]\n", argv[0]);
        fprintf(stderr, "       %s VERTEX_SPV GEOMETRY_SPV multistream SCATTER_SPV_OR_DASH_OR_DRIVER\n", argv[0]);
        fprintf(stderr, "       %s VERTEX_SPV STREAM0_SPV indirect-replay STREAM1_SPV ARGUMENTS_SPV [FRAGMENT_SPV]\n", argv[0]);
        fprintf(stderr, "       %s VERTEX_SPV GEOMETRY_SPV indirect-sequence ARGUMENTS_SPV CASE\n", argv[0]);
        fprintf(stderr, "       %s VERTEX_SPV - index-range bounded|empty|null-legacy|null-u16|null-indirect\n",
                argv[0]);
        return 2;
    }
    const bool driver = multistream && !strcmp(argv[4], "driver");
    const bool tagged = multistream && !driver && strcmp(argv[4], "-");
    const char *replay_scatter = replay ? getenv("WINETONG_VK_XFB_REPLAY_SCATTER") : NULL;
    const bool lower_replay = replay_scatter && getenv("WINETONG_VK_XFB_REPLAY_LOWER");
    const bool sequence_raster = sequence && !strcmp(sequence_profile, "raster");
    const bool attachments = replay ? argc == 7 : sequence_raster || (multistream && getenv("WINETONG_VK_XFB_ATTACHMENTS"));
    const bool dynamic_stride = sequence ?
        (sequence_raster || !strcmp(sequence_profile, "dynamic-stride") || !strcmp(sequence_profile, "dxvk")) :
        !replay && attachments && !getenv("WINETONG_VK_XFB_STATIC_STRIDE");
    const char *fragment = replay && attachments ? argv[6] : attachments ? getenv("WINETONG_VK_XFB_RASTER_FRAGMENT") : NULL;
    require(!sequence_raster || (fragment && !native_sequence), "sequence-raster-shaders");
    if (fragment)
        setvbuf(stdout, NULL, _IONBF, 0);
    const bool unused_attachments_required = attachments && !fragment;
    const bool empty_index_range = index_range && !strcmp(argv[4], "empty");
    const bool legacy_null_index = index_range && !strcmp(argv[4], "null-legacy");
    const bool u16_null_index = index_range && !strcmp(argv[4], "null-u16");
    const bool indirect_null_index = index_range && !strcmp(argv[4], "null-indirect");
    const bool null_index = legacy_null_index || u16_null_index || indirect_null_index;
    require(!index_range || empty_index_range || null_index || !strcmp(argv[4], "bounded"), "index-range-case");
    const VkBool32 discard = index_range || ((sequence || multistream || replay) && !fragment) ||
                             !strcmp(argv[3], "discard");
    const VkBool32 geometry_streams = (argc == 5 && !tagged && !index_range) || (sequence && !native_sequence);
    const bool dynamic_rendering = sequence || replay || driver || attachments ||
        (!multistream && getenv("WINETONG_VK_XFB_DYNAMIC") != NULL);
    const char *query_order = getenv("WINETONG_VK_XFB_QUERY");
    if (!query_order)
        query_order = getenv("WINETONG_VK_XFB_QUERY_INNER") ? "inside" : "outside";
    const bool begin_inside = !strcmp(query_order, "inside") || !strcmp(query_order, "begin-inside");
    const bool end_inside = !strcmp(query_order, "inside") || !strcmp(query_order, "end-inside");
    const char *capture = getenv("WINETONG_VK_XFB_CASE");
    if (!capture) capture = "regular";
    const bool overflow = !strcmp(capture, "overflow");
    const bool resume = !strcmp(capture, "resume");
    const uint32_t part_count = resume ? 2 : 1;
    const uint32_t vertex_count = sizeof(vertices) / sizeof(vertices[0]);
    const uint32_t written = overflow ? vertex_count - 1 : vertex_count;
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong DXVK stream shaders", .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult devices = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (devices == VK_SUCCESS || devices == VK_INCOMPLETE), "physical-device");
    VkPhysicalDeviceTransformFeedbackPropertiesEXT xfb_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT };
    VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &xfb_props };
    vkGetPhysicalDeviceProperties2(physical, &props);
    if (multistream || replay) {
        require(xfb_props.maxTransformFeedbackBuffers >= (tagged ? 1 : STREAM_SLOT_COUNT), "transform-feedback-buffers");
        if (tagged || replay_scatter)
            require(props.properties.limits.maxPerStageDescriptorStorageBuffers >= 8, "scatter-storage-buffers");
    }
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    const VkQueueFlags queue_flags = VK_QUEUE_GRAPHICS_BIT | (sequence || replay || tagged || driver ? VK_QUEUE_COMPUTE_BIT : 0);
    for (; family < count; ++family)
        if (families[family].queueCount && (families[family].queueFlags & queue_flags) == queue_flags)
            break;
    free(families);
    require(family < count, "graphics-queue");

    VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT unused_attachments = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT };
    VkPhysicalDeviceVulkan13Features vk13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = unused_attachments_required ? &unused_attachments : NULL,
        .dynamicRendering = dynamic_rendering };
    VkPhysicalDeviceVulkan12Features vk12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = dynamic_rendering ? &vk13 : NULL, .vulkanMemoryModel = VK_TRUE, .hostQueryReset = driver };
    VkPhysicalDeviceVulkan11Features vk11 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .pNext = &vk12, .shaderDrawParameters = VK_TRUE };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
        .pNext = &vk11, .transformFeedback = VK_TRUE, .geometryStreams = geometry_streams };
    if (geometry_streams || unused_attachments_required) {
        VkPhysicalDeviceTransformFeedbackFeaturesEXT supported_xfb = {
            .sType = xfb.sType, .pNext = unused_attachments_required ? &unused_attachments : NULL };
        VkPhysicalDeviceFeatures2 supported = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext = &supported_xfb };
        vkGetPhysicalDeviceFeatures2(physical, &supported);
        if (geometry_streams)
            require(supported_xfb.transformFeedback && supported_xfb.geometryStreams, "geometry-streams-feature");
    }
    if (unused_attachments_required)
        require(unused_attachments.dynamicRenderingUnusedAttachments, "dynamic-rendering-unused-attachments-feature");
    VkPhysicalDeviceRobustness2FeaturesEXT robustness = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT };
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, .pNext = &robustness };
    if (index_range) {
        VkPhysicalDeviceFeatures2 supported = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &maintenance5 };
        vkGetPhysicalDeviceFeatures2(physical, &supported);
        printf("WINETONG_VK_INDEX_RANGE_FEATURES maintenance5=%u robustBufferAccess2=%u\n",
               maintenance5.maintenance5, robustness.robustBufferAccess2);
        require(maintenance5.maintenance5 && robustness.robustBufferAccess2 &&
                (!null_index || robustness.nullDescriptor), "index-range-features");
        robustness.robustImageAccess2 = VK_FALSE;
        robustness.nullDescriptor = null_index;
        xfb.pNext = &maintenance5;
        robustness.pNext = &vk11;
    }
    const VkPhysicalDeviceFeatures features = { .geometryShader = VK_TRUE,
        .robustBufferAccess = index_range, .shaderClipDistance = VK_TRUE, .shaderCullDistance = VK_TRUE,
        .multiDrawIndirect = sequence && !strcmp(argv[5], "merged") };
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const char *extensions[4] = { VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME };
    uint32_t extension_count = 1;
    if (unused_attachments_required)
        extensions[extension_count++] = VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME;
    if (index_range) {
        extensions[extension_count++] = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
        extensions[extension_count++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    }
    const VkDeviceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &xfb,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features,
        .enabledExtensionCount = extension_count, .ppEnabledExtensionNames = extensions };
    printf("WINETONG_VK_STREAM_DEVICE gpu=%s type=%u enabledGeometryStreams=%u queries=%u raster=%s maxStreams=%u rendering=%s query=%s case=%s\n",
           props.properties.deviceName, props.properties.deviceType, geometry_streams,
           xfb_props.transformFeedbackQueries, argv[3], xfb_props.maxTransformFeedbackStreams,
           dynamic_rendering ? "dynamic" : "render-pass", query_order, capture);
    fflush(stdout);
    VkDevice device;
    check(vkCreateDevice(physical, &create, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind_xfb = (PFN_vkCmdBindTransformFeedbackBuffersEXT)
        vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT");
    PFN_vkCmdBeginTransformFeedbackEXT begin_xfb = (PFN_vkCmdBeginTransformFeedbackEXT)
        vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT");
    PFN_vkCmdEndTransformFeedbackEXT end_xfb = (PFN_vkCmdEndTransformFeedbackEXT)
        vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT");
    require(bind_xfb && begin_xfb && end_xfb, "transform-feedback-commands");
    PFN_vkCmdBeginQueryIndexedEXT begin_query = (PFN_vkCmdBeginQueryIndexedEXT)
        vkGetDeviceProcAddr(device, "vkCmdBeginQueryIndexedEXT");
    PFN_vkCmdEndQueryIndexedEXT end_query = (PFN_vkCmdEndQueryIndexedEXT)
        vkGetDeviceProcAddr(device, "vkCmdEndQueryIndexedEXT");
    VkQueryPool queries = VK_NULL_HANDLE;
    if (!sequence && xfb_props.transformFeedbackQueries && !tagged) {
        require(begin_query && end_query, "transform-feedback-query-commands");
        const VkQueryPoolCreateInfo info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT,
            .queryCount = replay ? REPLAY_QUERIES : driver ? STREAM_QUERY_COUNT : multistream ? 2 : part_count };
        check(vkCreateQueryPool(device, &info, NULL, &queries), "transform-feedback-query-pool");
    }

    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    if (!dynamic_rendering) {
        const VkSubpassDescription subpass = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS };
        const VkRenderPassCreateInfo pass_info = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .subpassCount = 1, .pSubpasses = &subpass };
        check(vkCreateRenderPass(device, &pass_info, NULL, &pass), "render-pass");
        const VkFramebufferCreateInfo fb_info = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = pass, .width = 1, .height = 1, .layers = 1 };
        check(vkCreateFramebuffer(device, &fb_info, NULL, &fb), "framebuffer");
    }
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "pipeline-layout");
    VkShaderModule vs = load_shader(device, argv[1]);
    struct vn_xfb_scatter_control scatter_config = { 0 };
    struct vn_xfb_scatter_control replay_layouts[REPLAY_STREAMS] = { 0 };
    VkShaderModule gs = VK_NULL_HANDLE;
    uint32_t stride_limit = xfb_props.maxTransformFeedbackBufferDataStride;
    if (stride_limit > xfb_props.maxTransformFeedbackStreamDataSize)
        stride_limit = xfb_props.maxTransformFeedbackStreamDataSize;
    if (stride_limit > xfb_props.maxTransformFeedbackBufferDataSize)
        stride_limit = xfb_props.maxTransformFeedbackBufferDataSize;
    if (tagged || lower_replay) {
        const struct vn_xfb_raster_limits limits = {
            .output_components = props.properties.limits.maxGeometryOutputComponents,
            .total_output_components = props.properties.limits.maxGeometryTotalOutputComponents };
        gs = load_tagged_shader(device, argv[2], limits.output_components / 4, stride_limit,
                                tagged && fragment ? &limits : NULL,
                                lower_replay ? 0 : UINT32_MAX, lower_replay ? &replay_layouts[0] : &scatter_config);
    } else if (strcmp(argv[2], "-")) {
        gs = load_shader(device, argv[2]);
    }
    const VkFormat vertex_format = sequence || multistream || replay ?
        VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
    const VkPrimitiveTopology topology = multistream && getenv("WINETONG_VK_XFB_TRIANGLES") ?
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkShaderModule fs = fragment ? load_shader(device, fragment) : VK_NULL_HANDLE;
    VkPipeline pipeline = create_pipeline(device, pass, layout, vs, gs, fs, discard, geometry_streams,
                                          vertex_format, topology, attachments, dynamic_stride);
    if (fragment) printf("WINETONG_XFB_RASTER pipeline dynamic_stride=%d\n", dynamic_stride);
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, gs, NULL);
    vkDestroyShaderModule(device, vs, NULL);

    int result;
    if (sequence || multistream || replay) {
        VkPipeline native = VK_NULL_HANDLE;
        if (replay) {
            require(queries != VK_NULL_HANDLE, "replay-transform-feedback-queries");
            const VkShaderModule vertex = load_shader(device, argv[1]);
            const VkShaderModule stream = lower_replay ? load_tagged_shader(device, argv[4],
                props.properties.limits.maxGeometryOutputComponents / 4, stride_limit,
                NULL, 1, &replay_layouts[1]) : load_shader(device, argv[4]);
            native = create_pipeline(device, pass, layout, vertex, stream, VK_NULL_HANDLE, VK_TRUE, VK_FALSE,
                                     vertex_format, topology, false, false);
            vkDestroyShaderModule(device, stream, NULL);
            vkDestroyShaderModule(device, vertex, NULL);
        } else if (driver) {
            const char *native_vertex = getenv("WINETONG_XFB_NATIVE_VERTEX");
            require(native_vertex && queries, "native-stream-query-shader");
            VkShaderModule shader = load_shader(device, native_vertex);
            native = create_pipeline(device, pass, layout, shader, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_TRUE, VK_FALSE,
                                     vertex_format, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, unused_attachments_required, false);
            vkDestroyShaderModule(device, shader, NULL);
        }
        const struct multistream_context ctx = { .physical = physical, .device = device, .queue = queue, .family = family,
            .pass = pass, .framebuffer = fb, .pipeline = pipeline, .native_pipeline = native,
            .queries = queries, .bind = bind_xfb,
            .begin = begin_xfb, .end = end_xfb, .begin_query = begin_query, .end_query = end_query };
        if (sequence)
            result = run_indirect_sequence(&ctx, argv[4], argv[5], sequence_profile, native_sequence ? 1 : 2,
                                           dynamic_stride, sequence_raster, &props.properties.limits);
        else if (replay)
            result = run_indirect_replay(&ctx, argv[5], replay_scatter,
                                         lower_replay ? replay_layouts : NULL, attachments);
        else
            result = run_multistream(&ctx, argv[4], scatter_config, topology, attachments, fragment != NULL, dynamic_stride);
        vkDestroyPipeline(device, native, NULL);
        goto destroy_graphics;
    }

    const struct buffer input = create_buffer(physical, device, sizeof(vertices), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const uint32_t indices[] = { 1, 1, 1, 1, 1 };
    struct buffer index = { 0 }, arguments = { 0 };
    if (index_range && !null_index) {
        index = create_buffer(physical, device, sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        memcpy(index.data, indices, sizeof(indices));
    }
    if (indirect_null_index) {
        const VkDrawIndexedIndirectCommand draw = {
            .indexCount = vertex_count, .instanceCount = 1, .firstIndex = 2, .vertexOffset = 1 };
        arguments = create_buffer(physical, device, sizeof(draw), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        memcpy(arguments.data, &draw, sizeof(draw));
    }
    const PFN_vkCmdBindIndexBuffer2KHR bind_index = index_range ?
        (PFN_vkCmdBindIndexBuffer2KHR)vkGetDeviceProcAddr(device, "vkCmdBindIndexBuffer2KHR") : NULL;
    require(!index_range || bind_index, "index-range-bind-command");
    const struct buffer output = create_buffer(physical, device, sizeof(vertices), VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
                                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer readback = create_buffer(physical, device, sizeof(vertices), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer counter = resume ?
        create_buffer(physical, device, sizeof(vertices), VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT) :
        (struct buffer) { 0 };
    const VkDeviceSize counter_offset = sizeof(uint32_t);
    if (resume) memset(counter.data, 0x5a, sizeof(vertices));
    memcpy(input.data, vertices, sizeof(vertices));
    memset(readback.data, 0xff, sizeof(vertices));

    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    if (queries) vkCmdResetQueryPool(cmd, queries, 0, part_count);
    vkCmdFillBuffer(cmd, output.handle, 0, sizeof(vertices), 0x7b7b7b7b);
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
    const VkRenderPassBeginInfo render = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = fb, .renderArea.extent = { 1, 1 } };
    const VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent = { 1, 1 }, .layerCount = 1 };
    for (uint32_t part = 0; part < part_count; ++part) {
        if (part) {
            const VkMemoryBarrier resume_counter = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT |
                                 VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
                .dstAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT |
                                 VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                                 VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                                 0, 1, &resume_counter, 0, NULL, 0, NULL);
        }
        if (dynamic_rendering)
            vkCmdBeginRendering(cmd, &rendering);
        else
            vkCmdBeginRenderPass(cmd, &render, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        const VkDeviceSize offset = 0, size = written * sizeof(vertices[0]);
        vkCmdBindVertexBuffers(cmd, 0, 1, &input.handle, &offset);
        bind_xfb(cmd, 0, 1, &output.handle, &offset, &size);
        if (queries && !begin_inside) begin_query(cmd, queries, part, 0, 0);
        begin_xfb(cmd, 0, part ? 1 : 0, part ? &counter.handle : NULL, part ? &counter_offset : NULL);
        if (queries && begin_inside) begin_query(cmd, queries, part, 0, 0);
        const uint32_t draw_vertices = resume ? (part ? vertex_count - 1 : 1) : vertex_count;
        if (index_range) {
            const VkIndexType index_type = u16_null_index ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            const VkDeviceSize index_size = null_index ? VK_WHOLE_SIZE : empty_index_range ? 0 : sizeof(indices);
            if (legacy_null_index)
                vkCmdBindIndexBuffer(cmd, VK_NULL_HANDLE, 0, index_type);
            else
                bind_index(cmd, index.handle, 0, index_size, index_type);
            if (indirect_null_index)
                vkCmdDrawIndexedIndirect(cmd, arguments.handle, 0, 1, sizeof(VkDrawIndexedIndirectCommand));
            else
                vkCmdDrawIndexed(cmd, draw_vertices, 1, 2, 1, 0);
        } else {
            vkCmdDraw(cmd, draw_vertices, 1, part, 0);
        }
        if (queries && end_inside) end_query(cmd, queries, part, 0);
        end_xfb(cmd, 0, resume ? 1 : 0, resume ? &counter.handle : NULL, resume ? &counter_offset : NULL);
        if (queries && !end_inside) end_query(cmd, queries, part, 0);
        if (dynamic_rendering)
            vkCmdEndRendering(cmd);
        else
            vkCmdEndRenderPass(cmd);
    }
    barrier.srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    const VkBufferCopy copy = { .size = sizeof(vertices) };
    vkCmdCopyBuffer(cmd, output.handle, readback.handle, 1, &copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFER_WRITE_BIT |
                           VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "fence");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, fence), "submit");
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)), "wait");
    int counts_match = 1;
    if (queries) {
        uint64_t counts[2][2];
        check(vkGetQueryPoolResults(device, queries, 0, part_count, part_count * sizeof(counts[0]), counts,
                                    sizeof(counts[0]), VK_QUERY_RESULT_64_BIT), "transform-feedback-results");
        for (uint32_t part = 0; part < part_count; ++part) {
            const uint32_t needed = resume ? (part ? vertex_count - 1 : 1) : vertex_count;
            const uint32_t captured = overflow ? written : needed;
            printf("WINETONG_VK_STREAM_QUERY written=%llu needed=%llu part=%u\n",
                   (unsigned long long)counts[part][0], (unsigned long long)counts[part][1], part);
            counts_match &= counts[part][0] == captured && counts[part][1] == needed;
        }
    }
    uint8_t expected[sizeof(vertices)];
    memset(expected, 0x7b, sizeof(expected));
    if (index_range) {
        const uint32_t vertex = empty_index_range || null_index ? 1 : 2;
        for (uint32_t i = 0; i < written; ++i)
            memcpy(expected + i * sizeof(vertices[0]), vertices[vertex], sizeof(vertices[0]));
    } else {
        memcpy(expected, vertices, written * sizeof(vertices[0]));
    }
    const int matches = memcmp(readback.data, expected, sizeof(expected)) == 0;
    const int direct_matches = memcmp(output.data, expected, sizeof(expected)) == 0;
    const bool counter_matches = !resume ||
        (((uint32_t *)counter.data)[0] == UINT32_C(0x5a5a5a5a) &&
         ((uint32_t *)counter.data)[1] == sizeof(vertices));
    printf("WINETONG_VK_STREAM_RESULT expected=%u bytes=%zu copyMatch=%d directMatch=%d countsMatch=%d\n",
           written, sizeof(vertices), matches, direct_matches, counts_match);
    if (resume)
        printf("WINETONG_VK_STREAM_COUNTER bytes=%u match=%d\n", ((uint32_t *)counter.data)[1], counter_matches);
    if (!matches || !direct_matches) {
        const uint32_t *words = readback.data, *direct = output.data;
        for (unsigned int i = 0; i < vertex_count; ++i) {
            const unsigned int j = 4 * i;
            printf("WINETONG_VK_STREAM_RAW vertex=%u copy=%08x,%08x,%08x,%08x direct=%08x,%08x,%08x,%08x\n",
                   i, words[j], words[j + 1], words[j + 2], words[j + 3],
                   direct[j], direct[j + 1], direct[j + 2], direct[j + 3]);
        }
    }

    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    if (resume) destroy_buffer(device, counter);
    destroy_buffer(device, readback);
    destroy_buffer(device, output);
    if (index.handle) destroy_buffer(device, index);
    if (arguments.handle) destroy_buffer(device, arguments);
    destroy_buffer(device, input);
    result = !(matches && direct_matches && counts_match && counter_matches);

destroy_graphics:
    vkDestroyQueryPool(device, queries, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyFramebuffer(device, fb, NULL);
    vkDestroyRenderPass(device, pass, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return result;
}
