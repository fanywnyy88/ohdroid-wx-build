/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_MSAA_SECONDARY_STATISTICS"
#include "vulkan-render-test.h"
#include <stdbool.h>

enum { width = 4, height = 4, pixels = width * height * 4, max_fields = 12 };
static const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
static const VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
static const VkImageUsageFlags depth_usage =
    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
static const VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_4_BIT;
static const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;

static VkPipeline create_pipeline(VkDevice device, VkPipelineLayout layout,
                                  const char *vert, const char *frag, const char *geom,
                                  bool color_blend, bool vertex_input, bool depth_resolve)
{
    const VkShaderModule vs = load_shader(device, vert), fs = load_shader(device, frag);
    const VkShaderModule gs = geom ? load_shader(device, geom) : VK_NULL_HANDLE;
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_GEOMETRY_BIT,
          .module = gs, .pName = "main" },
    };
    const VkVertexInputBindingDescription position = {
        .stride = 3 * sizeof(float), .inputRate = VK_VERTEX_INPUT_RATE_VERTEX };
    const VkVertexInputAttributeDescription attribute = { .format = VK_FORMAT_R32G32B32_SFLOAT };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = vertex_input, .pVertexBindingDescriptions = &position,
        .vertexAttributeDescriptionCount = vertex_input, .pVertexAttributeDescriptions = &attribute };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkPipelineViewportStateCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    const VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = states };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
    const VkSampleMask half_coverage = 3;
    const VkPipelineMultisampleStateCreateInfo msaa = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = samples,
        .pSampleMask = &half_coverage };
    const VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS };
    const VkPipelineColorBlendAttachmentState color = { .colorWriteMask = 0xf, .blendEnable = color_blend,
        .srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &color, .blendConstants = { 0, 0, 0, 0.5 } };
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = !depth_resolve, .pColorAttachmentFormats = depth_resolve ? NULL : &format,
        .depthAttachmentFormat = depth_resolve ? depth_format : VK_FORMAT_UNDEFINED };
    const VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering, .stageCount = gs ? 3 : 2, .pStages = stages, .pVertexInputState = &input,
        .pInputAssemblyState = &assembly, .pViewportState = &view, .pRasterizationState = &raster,
        .pMultisampleState = &msaa, .pDepthStencilState = depth_resolve ? &depth : NULL,
        .pColorBlendState = depth_resolve ? NULL : &blend, .pDynamicState = &dynamic, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "pipeline");
    vkDestroyShaderModule(device, gs, NULL);
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, vs, NULL);
    return pipeline;
}

enum {
    count_argument_offset = 4,
    draw_argument_offset = 16,
    draw_argument_stride = 24,
    max_draw_count = 3,
    draw_argument_size = draw_argument_offset + draw_argument_stride * max_draw_count,
    first_position_draw = 6,
    second_position_draw = 18,
    vertices_per_position_draw = 6,
    position_count = second_position_draw + vertices_per_position_draw,
};

struct indirect_draw {
    struct buffer arguments, indices;
    VkPipelineLayout layout;
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkPipeline writer;
    bool counted;
};

struct direct_draw {
    struct buffer indices, positions;
    PFN_vkCmdDrawMultiEXT draw;
    PFN_vkCmdDrawMultiIndexedEXT draw_indexed;
    bool shared_offset;
    bool outer_query;
};

struct render_targets {
    struct target multisample, resolved;
    bool depth_resolve;
};

static struct render_targets create_render_targets(VkPhysicalDevice physical, VkDevice device, bool depth_resolve)
{
    const VkExtent3D extent = { width, height, 1 };
    const VkFormat attachment_format = depth_resolve ? depth_format : format;
    const VkImageUsageFlags usage = depth_resolve ? depth_usage : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const VkImageAspectFlags aspect = depth_resolve ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    return (struct render_targets) {
        .multisample = create_attachment_samples(physical, device, attachment_format, extent, usage, aspect, samples),
        .resolved = create_attachment(physical, device, attachment_format, extent, usage, aspect),
        .depth_resolve = depth_resolve,
    };
}

static void check_depth_resolve_support(VkPhysicalDevice physical)
{
    VkPhysicalDeviceDepthStencilResolveProperties resolve = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES };
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &resolve };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    VkImageFormatProperties image = { 0 };
    const VkResult supported = vkGetPhysicalDeviceImageFormatProperties(physical, depth_format, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL, depth_usage, 0, &image);
    printf(VULKAN_TEST_TAG " depth_resolve format=%d image_format_status=%d samples=0x%x resolve_modes=0x%x\n",
           depth_format, supported, image.sampleCounts, resolve.supportedDepthResolveModes);
    check(supported, "depth-resolve-format");
    require((image.sampleCounts & samples) && (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
            (resolve.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT), "depth-resolve-features");
}

static struct indirect_draw create_indirect_draw(VkPhysicalDevice physical, VkDevice device,
                                                const char *shader, bool indexed, bool counted)
{
    struct indirect_draw draw = { .counted = counted };
    draw.arguments = create_buffer(physical, device, draw_argument_size,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    memset(draw.arguments.data, 0, draw_argument_size);
    if (indexed) {
        const uint16_t indices[] = { 99, 2, 3, 4 };
        draw.indices = create_buffer(physical, device, sizeof(indices),
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        memcpy(draw.indices.data, indices, sizeof(indices));
    }

    const VkDescriptorSetLayoutBinding binding = { .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    const VkDescriptorSetLayoutCreateInfo set_layout = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding };
    check(vkCreateDescriptorSetLayout(device, &set_layout, NULL, &draw.set_layout), "arguments-set-layout");
    const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    const VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size };
    check(vkCreateDescriptorPool(device, &pool, NULL, &draw.pool), "arguments-descriptor-pool");
    const VkDescriptorSetAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = draw.pool, .descriptorSetCount = 1, .pSetLayouts = &draw.set_layout };
    check(vkAllocateDescriptorSets(device, &allocate, &draw.set), "arguments-descriptor-set");
    const VkDescriptorBufferInfo buffer = { .buffer = draw.arguments.handle, .range = VK_WHOLE_SIZE };
    const VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = draw.set,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffer };
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    const VkPushConstantRange push = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = 2 * sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &draw.set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    check(vkCreatePipelineLayout(device, &layout, NULL, &draw.layout), "arguments-pipeline-layout");
    const VkShaderModule module = load_shader(device, shader);
    const VkComputePipelineCreateInfo writer = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .layout = draw.layout, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" } };
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &writer, NULL, &draw.writer), "arguments-writer");
    vkDestroyShaderModule(device, module, NULL);
    return draw;
}

static void write_draw_arguments(VkCommandBuffer cmd, const struct indirect_draw *draw)
{
    const uint32_t mode[] = { draw->indices.handle != VK_NULL_HANDLE, draw->counted };
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, draw->writer);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, draw->layout, 0, 1, &draw->set, 0, NULL);
    vkCmdPushConstants(cmd, draw->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mode), mode);
    vkCmdDispatch(cmd, 1, 1, 1);
    const VkBufferMemoryBarrier dependency = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = draw->arguments.handle, .offset = draw_argument_offset, .size = VK_WHOLE_SIZE };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         0, 0, NULL, 1, &dependency, 0, NULL);
}

static void draw_multiple(VkCommandBuffer cmd, const struct direct_draw *multi)
{
    if (multi->draw_indexed) {
        const int32_t shared = -5;
        const struct {
            VkMultiDrawIndexedInfoEXT draw;
            uint32_t padding[2];
        } draws[] = {
            { .draw = { .firstIndex = 1, .indexCount = 3, .vertexOffset = multi->shared_offset ? 2 : -5 } },
            { .draw = { .firstIndex = multi->shared_offset ? 5 : 9, .indexCount = 3, .vertexOffset = 2 } },
        };
        vkCmdBindIndexBuffer(cmd, multi->indices.handle, 0, VK_INDEX_TYPE_UINT16);
        multi->draw_indexed(cmd, 2, &draws[0].draw, 1, 0, sizeof(draws[0]),
                            multi->shared_offset ? &shared : NULL);
    } else {
        const struct {
            VkMultiDrawInfoEXT draw;
            uint32_t padding[2];
        } draws[] = {
            { .draw = { .firstVertex = 0, .vertexCount = 3 } },
            { .draw = { .firstVertex = 3, .vertexCount = 3 } },
        };
        multi->draw(cmd, 2, &draws[0].draw, 1, 0, sizeof(draws[0]));
    }
}

static void draw(VkCommandBuffer cmd, VkQueryPool query, VkPipeline pipeline, VkPipelineLayout layout,
                 const struct indirect_draw *indirect, const struct direct_draw *direct)
{
    const VkViewport viewport = { .width = width, .height = height, .maxDepth = 1 };
    const VkRect2D scissor = { { 0, 0 }, { width, height } };
    const uint32_t value = 9;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(value), &value);
    if (!direct->outer_query)
        vkCmdBeginQuery(cmd, query, 0, 0);
    if (direct->positions.handle) {
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &direct->positions.handle, &offset);
        vkCmdDraw(cmd, vertices_per_position_draw, 1, first_position_draw, 0);
        vkCmdDraw(cmd, vertices_per_position_draw, 1, second_position_draw, 0);
    } else if (direct->draw || direct->draw_indexed) {
        draw_multiple(cmd, direct);
    } else if (!indirect->writer) {
        vkCmdDraw(cmd, 3, 1, 0, 0);
    } else if (indirect->indices.handle) {
        vkCmdBindIndexBuffer(cmd, indirect->indices.handle, 0, VK_INDEX_TYPE_UINT16);
        if (indirect->counted)
            vkCmdDrawIndexedIndirectCount(cmd, indirect->arguments.handle, draw_argument_offset,
                indirect->arguments.handle, count_argument_offset, max_draw_count, draw_argument_stride);
        else
            vkCmdDrawIndexedIndirect(cmd, indirect->arguments.handle, draw_argument_offset, 1, 0);
    } else if (indirect->counted) {
        vkCmdDrawIndirectCount(cmd, indirect->arguments.handle, draw_argument_offset,
            indirect->arguments.handle, count_argument_offset, max_draw_count, draw_argument_stride);
    } else {
        vkCmdDrawIndirect(cmd, indirect->arguments.handle, draw_argument_offset, 1, 0);
    }
    if (!direct->outer_query)
        vkCmdEndQuery(cmd, query, 0);
}

static void record(VkCommandBuffer primary, VkCommandBuffer secondary, VkQueryPool query,
                   const struct render_targets *targets, struct buffer readback,
                   size_t result_size, VkPipeline pipeline, VkPipelineLayout layout,
                   const struct indirect_draw *indirect, const struct direct_draw *direct)
{
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(primary, &begin), "begin-primary");
    if (indirect->writer)
        write_draw_arguments(primary, indirect);
    const bool depth = targets->depth_resolve;
    const VkImageAspectFlags aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    const VkImageLayout rendering_layout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL :
                                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkAccessFlags attachment_write = depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT :
                                                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const VkPipelineStageFlags prepare_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        (depth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT : 0);
    VkImageMemoryBarrier prepare[] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = attachment_write,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = rendering_layout,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = targets->multisample.image, .subresourceRange = { aspect, 0, 1, 0, 1 } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = rendering_layout,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = targets->resolved.image, .subresourceRange = { aspect, 0, 1, 0, 1 } },
    };
    vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, prepare_stages,
                         0, 0, NULL, 0, NULL, 2, prepare);
    VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = targets->multisample.view, .imageLayout = rendering_layout,
        .resolveMode = depth ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT,
        .resolveImageView = targets->resolved.view, .resolveImageLayout = rendering_layout,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue.color.float32 = { 0, 0, 1, 1 } };
    if (depth)
        attachment.clearValue.depthStencil = (VkClearDepthStencilValue) { .depth = 0.75f };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
        .renderArea = { { 0, 0 }, { width, height } }, .layerCount = 1,
        .colorAttachmentCount = !depth, .pColorAttachments = depth ? NULL : &attachment,
        .pDepthAttachment = depth ? &attachment : NULL };
    if (secondary) {
        vkCmdBeginRendering(primary, &rendering);
        vkCmdExecuteCommands(primary, 1, &secondary);
    } else if (depth || direct->positions.handle) {
        rendering.flags = 0;
        if (direct->outer_query)
            vkCmdBeginQuery(primary, query, 0, 0);
        vkCmdBeginRendering(primary, &rendering);
        draw(primary, query, pipeline, layout, indirect, direct);
    } else {
        /* Native software reference for the attachment cut used by Venus. */
        VkRenderingAttachmentInfo work = attachment;
        work.resolveMode = VK_RESOLVE_MODE_NONE;
        work.resolveImageView = VK_NULL_HANDLE;
        work.resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        work.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        rendering.flags = 0;
        rendering.pColorAttachments = &work;
        vkCmdBeginRendering(primary, &rendering);
        draw(primary, query, pipeline, layout, indirect, direct);
        vkCmdEndRendering(primary);
        const VkMemoryBarrier preserve = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT };
        vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0, 1, &preserve, 0, NULL, 0, NULL);
        work = attachment;
        work.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        vkCmdBeginRendering(primary, &rendering);
    }
    vkCmdEndRendering(primary);
    if (direct->outer_query)
        vkCmdEndQuery(primary, query, 0);

    VkImageMemoryBarrier copy = prepare[1];
    copy.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    copy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    copy.oldLayout = rendering_layout;
    copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &copy);
    const VkBufferImageCopy region = { .imageSubresource = { aspect, 0, 0, 1 },
        .imageExtent = { width, height, 1 } };
    vkCmdCopyImageToBuffer(primary, targets->resolved.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           readback.handle, 1, &region);
    vkCmdCopyQueryPoolResults(primary, query, 0, 1, readback.handle, pixels, result_size,
                             flags | VK_QUERY_RESULT_WAIT_BIT);
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(primary), "end-primary");
}

int main(int argc, char **argv)
{
    const bool split_blend = argc == 4 && !strcmp(argv[3], "--split-reference-blend");
    const bool split_reference = split_blend || (argc == 4 && !strcmp(argv[3], "--split-reference"));
    const bool color_blend = split_blend || (argc == 4 && !strcmp(argv[3], "--all-statistics-blend"));
    const bool all_statistics = (argc == 4 || argc == 5) && !strcmp(argv[3], "--all-statistics");
    const bool geometry = all_statistics && argc == 5;
    const bool counted_indexed = argc == 5 && !strcmp(argv[3], "--counted-indexed-indirect");
    const bool counted = counted_indexed || (argc == 5 && !strcmp(argv[3], "--counted-indirect"));
    const bool indexed = counted_indexed || (argc == 5 && !strcmp(argv[3], "--indexed-indirect"));
    const bool indirect = counted || indexed || (argc == 5 && !strcmp(argv[3], "--indirect"));
    const bool multi_shared = argc == 4 && !strcmp(argv[3], "--shared-indexed-multi-draw");
    const bool multi_indexed = multi_shared || (argc == 4 && !strcmp(argv[3], "--indexed-multi-draw"));
    const bool multi = multi_indexed || (argc == 4 && !strcmp(argv[3], "--multi-draw"));
    const bool depth_resolve = argc == 4 && !strcmp(argv[3], "--depth-resolve-outer-query");
    const bool outer_query_reference = argc == 4 && !strcmp(argv[3], "--vertex-input-outer-query-reference");
    const bool vertex_input_outer = outer_query_reference || (argc == 4 && !strcmp(argv[3], "--vertex-input-outer-query"));
    const bool outer_query = depth_resolve || vertex_input_outer;
    const bool vertex_input_inline = vertex_input_outer || (argc == 4 && !strcmp(argv[3], "--vertex-input-inline"));
    const bool vertex_input = vertex_input_inline || (argc == 4 && !strcmp(argv[3], "--vertex-input"));
    const bool full = all_statistics || indirect || color_blend || multi || vertex_input || depth_resolve;
    const bool two_corners = multi || vertex_input;
    const bool vertex = full || split_reference || (argc == 4 && !strcmp(argv[3], "--vertex-statistics"));
    require(argc == 3 || vertex,
            "usage: VERT.spv FRAG.spv [--vertex-statistics|--split-reference|--all-statistics [GEOM.spv]"
            "|--all-statistics-blend|--split-reference-blend|--indirect COMPUTE.spv|--indexed-indirect COMPUTE.spv"
            "|--counted-indirect COMPUTE.spv|--counted-indexed-indirect COMPUTE.spv"
            "|--multi-draw|--indexed-multi-draw|--shared-indexed-multi-draw|--vertex-input|--vertex-input-inline"
            "|--vertex-input-outer-query|--vertex-input-outer-query-reference|--depth-resolve-outer-query]");
    const unsigned fragment = full ? 7 : vertex ? 3 : 2;
    const unsigned availability = full ? max_fields - 1 : fragment + 1;
    const size_t result_size = (availability + 1) * sizeof(uint64_t);
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical");
    require(count == 1, "one-device");
    if (depth_resolve)
        check_depth_resolve_support(physical);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    const VkQueueFlags required_queue = VK_QUEUE_GRAPHICS_BIT | (indirect || depth_resolve ? VK_QUEUE_COMPUTE_BIT : 0);
    uint32_t family = 0;
    while (family < count && (families[family].queueFlags & required_queue) != required_queue)
        ++family;
    free(families);
    require(family < count, "graphics-queue");
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    VkPhysicalDeviceMultiDrawFeaturesEXT multi_draw = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
        .pNext = multi ? &multi_draw : NULL };
    VkPhysicalDeviceVulkan12Features vk12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = full ? &xfb : NULL };
    VkPhysicalDeviceDynamicRenderingFeatures dynamic = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
        .pNext = &vk12 };
    VkPhysicalDeviceFeatures2 available = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &dynamic };
    vkGetPhysicalDeviceFeatures2(physical, &available);
    require(dynamic.dynamicRendering && vk12.hostQueryReset && available.features.pipelineStatisticsQuery &&
            available.features.fragmentStoresAndAtomics, "statistics-features");
    const uint32_t gpu_counts[] = { 1, 0, 2, 5 };
    if (counted) {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(physical, &properties);
        require(vk12.drawIndirectCount && properties.limits.maxDrawIndirectCount >= gpu_counts[3],
                "counted-indirect-support");
        printf(VULKAN_TEST_TAG " counted indexed=%u max_draw_indirect_count=%u batch=%u\n",
               indexed, properties.limits.maxDrawIndirectCount, max_draw_count);
    }
    vk12 = (VkPhysicalDeviceVulkan12Features) {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = full ? &xfb : NULL,
        .drawIndirectCount = counted, .hostQueryReset = VK_TRUE,
    };
    require(!full || xfb.transformFeedback, "transform-feedback");
    require(!geometry || available.features.geometryShader, "geometry-shader");
    if (multi && !multi_draw.multiDraw) {
        vkDestroyInstance(instance, NULL);
        return 77;
    }
    xfb.geometryStreams = VK_FALSE;
    const char *const extensions[] = { VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME, VK_EXT_MULTI_DRAW_EXTENSION_NAME };
    const VkPhysicalDeviceFeatures enabled = { .pipelineStatisticsQuery = VK_TRUE, .fragmentStoresAndAtomics = VK_TRUE,
        .geometryShader = geometry };
    const VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dynamic,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &enabled,
        .enabledExtensionCount = multi ? 2 : full ? 1 : 0, .ppEnabledExtensionNames = extensions };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    const struct indirect_draw gpu_draw = indirect ? create_indirect_draw(physical, device, argv[4], indexed, counted) :
                                                    (struct indirect_draw){ 0 };
    struct direct_draw batched = { .shared_offset = multi_shared, .outer_query = outer_query };
    if (multi_indexed) {
        batched.draw_indexed = (PFN_vkCmdDrawMultiIndexedEXT)vkGetDeviceProcAddr(device, "vkCmdDrawMultiIndexedEXT");
        require(batched.draw_indexed != NULL, "indexed-multi-draw-command");
        /* Three index ranges yield vertices 0..2, 3..5 with -5, and 3..5 with +2. */
        const uint16_t indices[] = { 99, 5, 6, 7, 99, 8, 9, 10, 99, 1, 2, 3 };
        batched.indices = create_buffer(physical, device, sizeof(indices),
            VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        memcpy(batched.indices.data, indices, sizeof(indices));
    } else if (multi) {
        batched.draw = (PFN_vkCmdDrawMultiEXT)vkGetDeviceProcAddr(device, "vkCmdDrawMultiEXT");
        require(batched.draw != NULL, "multi-draw-command");
    }
    if (vertex_input) {
        float positions[position_count][3] = { { 0 } };
        const float upper[][3] = { { -1, -1, 0 }, { 1, -1, 0 }, { -1, 1, 0 } };
        const float lower[][3] = { { 0.25, 1, 0 }, { 1, 0.25, 0 }, { 1, 1, 0 } };
        /* Unused vertices and one triangle per draw lie wholly outside the clip volume. */
        for (unsigned i = 0; i < position_count; ++i)
            positions[i][0] = 4;
        memcpy(&positions[first_position_draw], upper, sizeof(upper));
        memcpy(&positions[second_position_draw + 3], lower, sizeof(lower));
        batched.positions = create_buffer(physical, device, sizeof(positions), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        memcpy(batched.positions.data, positions, sizeof(positions));
        printf(VULKAN_TEST_TAG " vertex_input first_vertex=%u,%u recording=%s\n",
               first_position_draw, second_position_draw,
               outer_query ? "outer-query" : vertex_input_inline ? "inline" : "secondary");
    }

    const struct render_targets targets = create_render_targets(physical, device, depth_resolve);
    const struct buffer readback = create_buffer(physical, device, pixels + result_size,
                                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkPushConstantRange range = { .stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .size = sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "layout");
    VkPipeline pipeline = create_pipeline(device, layout, argv[1], argv[2], geometry ? argv[4] : NULL,
                                          color_blend, vertex_input, depth_resolve);
    VkPipelineLayout recording_layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &recording_layout), "compatible-layout");
    VkQueryPipelineStatisticFlags statistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
        VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
        VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
    if (vertex)
        statistics |= VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT;
    if (full)
        statistics |= VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
    const VkQueryPoolCreateInfo query_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = 1, .pipelineStatistics = statistics };
    VkQueryPool query;
    check(vkCreateQueryPool(device, &query_info, NULL, &query), "query");
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "pool");
    VkCommandBufferAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = 1 };
    VkCommandBuffer primary, secondary;
    check(vkAllocateCommandBuffers(device, &allocate, &secondary), "allocate-secondary");
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    check(vkAllocateCommandBuffers(device, &allocate, &primary), "allocate-primary");
    const VkCommandBufferInheritanceRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO, .rasterizationSamples = samples,
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &format };
    const VkCommandBufferInheritanceInfo inherit = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
        .pNext = &rendering };
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT, .pInheritanceInfo = &inherit };
    if (split_reference || vertex_input_inline || depth_resolve) {
        secondary = VK_NULL_HANDLE;
    } else {
        check(vkBeginCommandBuffer(secondary, &begin), "begin-secondary");
        draw(secondary, query, pipeline, recording_layout, &gpu_draw, &batched);
        check(vkEndCommandBuffer(secondary), "end-secondary");
    }
    record(primary, secondary, query, &targets, readback, result_size, pipeline, layout, &gpu_draw, &batched);

    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &primary };
    uint64_t expected_fragments = 0;
    const unsigned runs = counted ? sizeof(gpu_counts) / sizeof(gpu_counts[0]) : 3;
    for (unsigned run = 0; run < runs; ++run) {
        if (indirect)
            memset(gpu_draw.arguments.data, 0, draw_argument_size);
        if (counted)
            memcpy(gpu_draw.arguments.data, &gpu_counts[run], sizeof(gpu_counts[run]));
        unsigned active_primitives = vertex_input ? 4 : multi ? 2 : 1;
        if (counted)
            active_primitives = gpu_counts[run] < max_draw_count ? gpu_counts[run] : max_draw_count;
        if (run == 2) {
            check(vkResetCommandBuffer(primary, 0), "reset-primary");
            record(primary, secondary, query, &targets, readback, result_size, pipeline, layout, &gpu_draw, &batched);
        }
        uint64_t result[max_fields] = { 0 };
        result[availability] = UINT64_MAX;
        vkResetQueryPool(device, query, 0, 1);
        const VkResult reset = vkGetQueryPoolResults(device, query, 0, 1, result_size, result, result_size,
                                                     flags | VK_QUERY_RESULT_PARTIAL_BIT);
        require((reset == VK_NOT_READY || reset == VK_SUCCESS) && !result[availability], "reset-unavailable");
        memset(readback.data, 0, pixels + result_size);
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
        check(vkQueueWaitIdle(queue), "wait");
        const unsigned char *rgba = readback.data;
        const uint64_t *gpu_query = (const uint64_t *)(rgba + pixels);
        const VkResult ready = vkGetQueryPoolResults(device, query, 0, 1, result_size, result, result_size, flags);
        if (depth_resolve) {
            const float *depth = readback.data;
            printf(VULKAN_TEST_TAG " run=%u depth_sample_zero=%.6f cleared_depth=%.6f"
                   " ready=%d cpu_available=%llu gpu_available=%llu clip=%llu/%llu ia=%llu/%llu vs=%llu fs=%llu\n",
                   run, depth[0], depth[width * height - 1], ready,
                   (unsigned long long)result[availability], (unsigned long long)gpu_query[availability],
                   (unsigned long long)result[5], (unsigned long long)result[6],
                   (unsigned long long)result[0], (unsigned long long)result[1], (unsigned long long)result[2],
                   (unsigned long long)result[fragment]);
            require(depth[0] == 0.25f && depth[width * height - 1] == 0.75f, "resolved-depth-sample-zero");
        }
        if (vertex_input && ready == VK_NOT_READY) {
            const unsigned char *last = rgba + pixels - 4;
            printf(VULKAN_TEST_TAG " run=%u query_unavailable cpu=%llu gpu=%llu"
                   " resolve=%u,%u,%u,%u second_resolve=%u,%u,%u,%u\n", run,
                   (unsigned long long)result[availability], (unsigned long long)gpu_query[availability],
                   rgba[0], rgba[1], rgba[2], rgba[3], last[0], last[1], last[2], last[3]);
        }
        check(ready, "query-ready");
        require(!memcmp(result, gpu_query, availability * sizeof(uint64_t)) &&
                gpu_query[availability], "gpu-copy-query");
        if (!run)
            expected_fragments = result[fragment];
        if (full) {
            const unsigned clear_pixel = two_corners ? (2 * width + 2) * 4 : pixels - 4;
            if (!depth_resolve)
                printf(VULKAN_TEST_TAG " run=%u geometry=%d gs=%llu gs_primitives=%llu clip=%llu clip_primitives=%llu"
                       " tcs=%llu tes=%llu cs=%llu uncovered=%u,%u,%u,%u\n",
                       run, geometry, (unsigned long long)result[3], (unsigned long long)result[4],
                       (unsigned long long)result[5], (unsigned long long)result[6], (unsigned long long)result[8],
                       (unsigned long long)result[9], (unsigned long long)result[10],
                       rgba[clear_pixel], rgba[clear_pixel + 1], rgba[clear_pixel + 2], rgba[clear_pixel + 3]);
            const uint64_t primitives = geometry ? 2 : active_primitives;
            const bool output_matches = outer_query_reference ? result[6] >= 2 :
                                        result[6] == (vertex_input ? 2 : primitives);
            require(result[3] == geometry && result[4] == (geometry ? primitives : 0) &&
                    result[5] == primitives && output_matches &&
                    !result[8] && !result[9] && !result[10], "full-query-fields");
            if (!depth_resolve)
                require(!rgba[clear_pixel] && !rgba[clear_pixel + 1] && rgba[clear_pixel + 2] == 255 &&
                        rgba[clear_pixel + 3] == 255, "resolved-clear");
        }
        const uint64_t minimum_fragments = full ? active_primitives : width * height;
        const unsigned fragment_repeats = counted ? active_primitives : 1;
        require(result[0] == 3 * active_primitives && result[1] == active_primitives &&
                (!vertex || result[2] == 3 * active_primitives) &&
                result[fragment] >= minimum_fragments && result[fragment] == expected_fragments * fragment_repeats &&
                result[availability], "query-fields");
        if (depth_resolve)
            continue;
        const unsigned resolved_red = !active_primitives ? 0 : color_blend ? 64 : 128;
        for (unsigned i = 0; i < (full ? 4 : pixels); i += 4)
            require((rgba[i] == resolved_red || (resolved_red && rgba[i] == resolved_red - 1)) &&
                    !rgba[i + 1] && rgba[i + 2] == 255 && rgba[i + 3] == 255, "resolved-samples");
        if (two_corners) {
            const unsigned char *last = rgba + pixels - 4;
            printf(VULKAN_TEST_TAG " run=%u indexed=%d shared_offset=%d second_resolve=%u,%u,%u,%u\n",
                   run, multi_indexed, multi_shared, last[0], last[1], last[2], last[3]);
            require(!memcmp(rgba, last, 4), "resolved-second-draw");
        }
        printf(VULKAN_TEST_TAG " run=%u ia=%llu primitives=%llu vs=%llu fs=%llu available=%llu resolve=%u,%u,%u,%u\n",
               run, (unsigned long long)result[0], (unsigned long long)result[1],
               (unsigned long long)(vertex ? result[2] : 0), (unsigned long long)result[fragment],
               (unsigned long long)result[availability], rgba[0], rgba[1], rgba[2], rgba[3]);
    }

    vkDestroyCommandPool(device, pool, NULL);
    if (multi_indexed) {
        vkDestroyBuffer(device, batched.indices.handle, NULL);
        vkFreeMemory(device, batched.indices.memory, NULL);
    }
    if (vertex_input) {
        vkDestroyBuffer(device, batched.positions.handle, NULL);
        vkFreeMemory(device, batched.positions.memory, NULL);
    }
    if (indirect) {
        vkDestroyPipeline(device, gpu_draw.writer, NULL);
        vkDestroyPipelineLayout(device, gpu_draw.layout, NULL);
        vkDestroyDescriptorPool(device, gpu_draw.pool, NULL);
        vkDestroyDescriptorSetLayout(device, gpu_draw.set_layout, NULL);
        vkDestroyBuffer(device, gpu_draw.indices.handle, NULL);
        vkFreeMemory(device, gpu_draw.indices.memory, NULL);
        vkDestroyBuffer(device, gpu_draw.arguments.handle, NULL);
        vkFreeMemory(device, gpu_draw.arguments.memory, NULL);
    }
    vkDestroyQueryPool(device, query, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, recording_layout, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyBuffer(device, readback.handle, NULL);
    vkFreeMemory(device, readback.memory, NULL);
    vkDestroyImageView(device, targets.resolved.view, NULL);
    vkDestroyImage(device, targets.resolved.image, NULL);
    vkFreeMemory(device, targets.resolved.memory, NULL);
    vkDestroyImageView(device, targets.multisample.view, NULL);
    vkDestroyImage(device, targets.multisample.image, NULL);
    vkFreeMemory(device, targets.multisample.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
