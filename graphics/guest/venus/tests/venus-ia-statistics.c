/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_IA_STATISTICS"
#include "vulkan-render-test.h"
#include <stdbool.h>
#include <stddef.h>

enum { WIDTH = 4, HEIGHT = 2, COUNT = 3, ROW = 9, WIDE = 8,
       COPY32 = WIDE + COUNT * ROW * sizeof(uint64_t),
       QUERY_BYTES = COPY32 + COUNT * ROW * sizeof(uint32_t), IMAGE_BYTES = WIDTH * HEIGHT * 4 };
enum { DRAW_OFFSET = 16, DRAW_STRIDE = 24, LEFT_DRAW_COUNT = 64, MAX_DRAWS = LEFT_DRAW_COUNT + 1,
       INDEXED_OFFSET = DRAW_OFFSET + DRAW_STRIDE * MAX_DRAWS };
enum { ORDINARY_MULTIDRAW_COUNT = 3, LARGE_DRAW_COUNT = 130, LARGE_COUNT_EXCESS = 137,
       DRAW_COUNT_OFFSET = 4, INDEXED_COUNT_OFFSET = 12 };
enum { XFB_COUNT_OFFSET = 8, XFB_VERTEX_STRIDE = 12, XFB_BIAS = 12,
       XFB_BYTE_COUNT = XFB_BIAS + 4 * XFB_VERTEX_STRIDE + 4 };

enum { RESTART_INDICES = 131, RESTART_VERTICES = 124, RESTART_PRIMITIVES = 116 };
enum { GEOMETRY_INVOCATIONS = 3, DRAW_TAG_VERTEX_STRIDE = 48 };
enum { GS_CAPTURE_BYTES = 3 * sizeof(uint32_t),
       GS_QUERY_OFFSET = (QUERY_BYTES + 7) & ~7 };
enum { INSTANCE_ATTRIBUTE_BINDING = 2, INSTANCE_ATTRIBUTE_COUNT = 262144 + 4 };

struct instance_attribute {
    uint16_t guard;
    uint16_t value;
    uint32_t padding;
};

struct geometry_capture {
    struct buffer output;
    VkQueryPool pool;
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind;
    PFN_vkCmdBeginTransformFeedbackEXT begin;
    PFN_vkCmdEndTransformFeedbackEXT end;
};

struct index_input {
    VkBuffer buffer;
    VkDeviceSize offset;
    VkIndexType type;
    VkDrawIndexedIndirectCommand draw;
};

struct fragment_counter {
    VkDescriptorPool pool;
    VkDescriptorSetLayout layout;
    VkDescriptorSet set;
    struct buffer buffer;
};

struct indirect_draws {
    struct buffer draws;
    struct buffer counts;
    PFN_vkCmdDrawIndirectByteCountEXT draw_byte_count;
    int tagged;
    int fixed_counts;
    int single_draws;
    uint32_t ordinary_draw_count;
    int ordinary_counted;
    int large_counted;
    bool draw_index_overflow;
    VkDeviceSize ordinary_indexed_offset;
    uint32_t gpu_draw_count;
    uint32_t last_left;
};

static const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
static const VkQueryResultFlags result_flags = VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;

static VkPipeline make_graphics(VkDevice device, VkPipelineLayout layout, const char *vertex, const char *fragment,
                                const char *geometry, int restart, int discard_draw, bool instance_attributes)
{
    const VkShaderModule vs = load_shader(device, vertex);
    const VkShaderModule fs = load_shader(device, fragment);
    const VkShaderModule gs = geometry ? load_shader(device, geometry) : VK_NULL_HANDLE;
    const VkPipelineShaderStageCreateInfo shaders[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_GEOMETRY_BIT,
          .module = gs, .pName = "main" },
    };
    const VkVertexInputBindingDescription binding = {
        .binding = INSTANCE_ATTRIBUTE_BINDING, .stride = sizeof(struct instance_attribute),
        .inputRate = VK_VERTEX_INPUT_RATE_INSTANCE,
    };
    const VkVertexInputAttributeDescription attribute = {
        .location = 0, .binding = INSTANCE_ATTRIBUTE_BINDING, .format = VK_FORMAT_R16_UINT,
        .offset = offsetof(struct instance_attribute, value),
    };
    const VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = instance_attributes, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = instance_attributes, .pVertexAttributeDescriptions = &attribute,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkViewport viewport = { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 };
    const VkPipelineViewportStateCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &viewport,
        .scissorCount = 1 };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
    const VkPipelineMultisampleStateCreateInfo msaa = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineColorBlendAttachmentState color = { .colorWriteMask = 0xf };
    const VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &color };
    VkDynamicState choices[4] = { VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_SCISSOR };
    uint32_t dynamic_count = 2;
    if (restart)
        choices[dynamic_count++] = VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE;
    if (discard_draw)
        choices[dynamic_count++] = VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE;
    const VkPipelineDynamicStateCreateInfo dynamic = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = dynamic_count, .pDynamicStates = choices };
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &color_format };
    const VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering, .stageCount = gs ? 3 : 2, .pStages = shaders, .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &assembly, .pViewportState = &view, .pRasterizationState = &raster,
        .pMultisampleState = &msaa, .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "graphics");
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, gs, NULL);
    vkDestroyShaderModule(device, vs, NULL);
    return pipeline;
}

static VkPipeline make_compute(VkDevice device, VkPipelineLayout layout, const char *path)
{
    const VkShaderModule shader = load_shader(device, path);
    const VkComputePipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .layout = layout, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" } };
    VkPipeline pipeline;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "compute");
    vkDestroyShaderModule(device, shader, NULL);
    return pipeline;
}

static void write_draw_commands(VkCommandBuffer cmd, const struct indirect_draws *indirect,
                                const VkDrawIndexedIndirectCommand *right, int restart)
{
    if (indirect->ordinary_draw_count) {
        const VkDrawIndirectCommand left = { 4, 2, 0, 0 };
        if (indirect->draw_byte_count) {
            const uint32_t bytes = XFB_BYTE_COUNT;
            vkCmdUpdateBuffer(cmd, indirect->counts.handle, XFB_COUNT_OFFSET, sizeof(bytes), &bytes);
        } else {
            vkCmdUpdateBuffer(cmd, indirect->draws.handle, DRAW_OFFSET, sizeof(left), &left);
        }
        vkCmdUpdateBuffer(cmd, indirect->draws.handle, indirect->ordinary_indexed_offset, sizeof(*right), right);
        if (indirect->ordinary_counted) {
            const uint32_t counts[] = { UINT32_MAX, indirect->gpu_draw_count, 0, indirect->gpu_draw_count };
            vkCmdUpdateBuffer(cmd, indirect->counts.handle, 0, sizeof(counts), counts);
        }
        if (indirect->ordinary_draw_count > 1) {
            VkDrawIndirectCommand left_tail[] = {
                { 4, indirect->ordinary_counted ? 1 : 0, 9, 0 }, { 4, 1, 3, 2 },
            };
            VkDrawIndexedIndirectCommand right_tail[] = {
                { indirect->ordinary_counted ? 3 : 0, indirect->ordinary_counted ? 1 : 9, 0, 0, 0 },
                { 3, 2, 3, 3, 4 },
            };
            if (indirect->draw_index_overflow) {
                left_tail[1].instanceCount = 262144;
                right_tail[1].instanceCount = 262144;
            }
            for (size_t i = 0; i < sizeof(left_tail) / sizeof(left_tail[0]); ++i) {
                const uint32_t slot = (i + 1) * (indirect->large_counted ? 64 : 1);
                const VkDeviceSize offset = slot * DRAW_STRIDE;
                vkCmdUpdateBuffer(cmd, indirect->draws.handle, DRAW_OFFSET + offset, sizeof(left_tail[i]), &left_tail[i]);
                vkCmdUpdateBuffer(cmd, indirect->draws.handle, indirect->ordinary_indexed_offset + offset, sizeof(right_tail[i]), &right_tail[i]);
            }
        }
        const VkMemoryBarrier publish = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             0, 1, &publish, 0, NULL, 0, NULL);
        return;
    }
    /* The vertex shader uses the index modulo three for position. */
    const struct {
        unsigned slot;
        VkDrawIndirectCommand command;
    } left[] = {
        { 0, { 4, 2, 0, 0 } },
        { 1, { 4, 1, 0, 0 } },
        { indirect->last_left, { 4, 3, indirect->tagged ? DRAW_TAG_VERTEX_STRIDE : 0, 0 } },
        { LEFT_DRAW_COUNT, { 4, 7, 0, 0 } },  /* Excluded by the GPU count. */
    };
    for (unsigned i = 0; i < sizeof(left) / sizeof(left[0]); ++i)
        vkCmdUpdateBuffer(cmd, indirect->draws.handle, DRAW_OFFSET + DRAW_STRIDE * left[i].slot,
                          sizeof(left[i].command), &left[i].command);
    VkDrawIndexedIndirectCommand indexed = *right;
    if (indirect->tagged)
        indexed.vertexOffset = 2 * DRAW_TAG_VERTEX_STRIDE;
    vkCmdUpdateBuffer(cmd, indirect->draws.handle, INDEXED_OFFSET, sizeof(indexed), &indexed);
    if (restart || indirect->tagged) {
        if (indirect->tagged)
            indexed.vertexOffset = 3 * DRAW_TAG_VERTEX_STRIDE;
        else
            indexed.instanceCount = 2;
        vkCmdUpdateBuffer(cmd, indirect->draws.handle, INDEXED_OFFSET + DRAW_STRIDE, sizeof(indexed), &indexed);
    }
    const uint32_t counts[] = { 0x1234, LEFT_DRAW_COUNT, 0, 3 };
    vkCmdUpdateBuffer(cmd, indirect->counts.handle, 0, sizeof(counts), counts);
    const VkMemoryBarrier publish = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                         0, 1, &publish, 0, NULL, 0, NULL);
}

static struct fragment_counter create_fragment_counter(VkPhysicalDevice physical, VkDevice device, int geometry, bool draw_index, bool instance_batches)
{
    struct fragment_counter counter = { 0 };
    const size_t words = 1 + (geometry ? GEOMETRY_INVOCATIONS + 2 + 3 : 0) + (draw_index ? 4 : 0) + instance_batches;
    const size_t count_size = (COUNT + 1) * words * sizeof(uint32_t);
    counter.buffer = create_buffer(physical, device, count_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    memset(counter.buffer.data, 0, count_size);
    const VkDescriptorSetLayoutBinding binding = {
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT };
    const VkDescriptorSetLayoutCreateInfo layout = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding };
    check(vkCreateDescriptorSetLayout(device, &layout, NULL, &counter.layout), "app-set-layout");
    const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    const VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size };
    check(vkCreateDescriptorPool(device, &pool, NULL, &counter.pool), "app-descriptor-pool");
    const VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = counter.pool, .descriptorSetCount = 1, .pSetLayouts = &counter.layout };
    check(vkAllocateDescriptorSets(device, &alloc, &counter.set), "app-descriptor");
    const VkDescriptorBufferInfo buffer = { counter.buffer.handle, 0, VK_WHOLE_SIZE };
    const VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = counter.set, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &buffer };
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return counter;
}

static void select_counter(VkCommandBuffer cmd, VkPipelineLayout layout, VkDescriptorSet set, uint32_t index)
{
    if (!set)
        return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(index), &index);
}

static void render(VkCommandBuffer cmd, VkQueryPool pool, VkPipeline graphics, struct target target,
                   const struct index_input *indices, const struct indirect_draws *indirect, int restart,
                   VkPipelineLayout layout, VkDescriptorSet fragment_set, int split_counters, int split_rendering,
                   const struct geometry_capture *capture, int discard_draw)
{
    VkImageMemoryBarrier image = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = target.image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 0, NULL, 0, NULL, 1, &image);

    VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = target.view, .imageLayout = image.newLayout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    const VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = { WIDTH, HEIGHT },
        .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &attachment };
    const VkRect2D left = { .extent = { WIDTH / 2, HEIGHT } };
    const VkRect2D right = { .offset.x = WIDTH / 2, .extent = { WIDTH / 2, HEIGHT } };

    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, graphics);
    vkCmdSetScissor(cmd, 0, 1, &left);
    vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
    if (discard_draw)
        vkCmdSetRasterizerDiscardEnable(cmd, VK_FALSE);
    if (restart)
        vkCmdSetPrimitiveRestartEnable(cmd, VK_FALSE);
    select_counter(cmd, layout, fragment_set, split_counters ? 0 : 2);
    if (pool)
        vkCmdBeginQuery(cmd, pool, 0, 0);
    if (capture) {
        const VkDeviceSize offset = 0, size = GS_CAPTURE_BYTES;
        capture->bind(cmd, 0, 1, &capture->output.handle, &offset, &size);
        vkCmdBeginQuery(cmd, capture->pool, 0, 0);
        capture->begin(cmd, 0, 0, NULL, NULL);
    }
    if (indirect && indirect->ordinary_draw_count) {
        if (indirect->draw_byte_count) {
            indirect->draw_byte_count(cmd, 2, 1, indirect->counts.handle, XFB_COUNT_OFFSET,
                                      XFB_BIAS, XFB_VERTEX_STRIDE);
        } else if (indirect->ordinary_counted) {
            vkCmdDrawIndirectCount(cmd, indirect->draws.handle, DRAW_OFFSET, indirect->counts.handle,
                                   DRAW_COUNT_OFFSET, indirect->ordinary_draw_count, DRAW_STRIDE);
        } else {
            vkCmdDrawIndirect(cmd, indirect->draws.handle, DRAW_OFFSET, indirect->ordinary_draw_count, DRAW_STRIDE);
        }
    } else if (indirect) {
        vkCmdDraw(cmd, 4, 1, 0, 0);
        vkCmdDrawIndirect(cmd, indirect->draws.handle, DRAW_OFFSET, 1, DRAW_STRIDE);
        if (indirect->single_draws) {
            const uint32_t slots[] = { 0, 1, indirect->last_left };
            for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); ++i)
                vkCmdDrawIndirect(cmd, indirect->draws.handle, DRAW_OFFSET + slots[i] * DRAW_STRIDE, 1, DRAW_STRIDE);
        } else if (indirect->fixed_counts) {
            vkCmdDrawIndirect(cmd, indirect->draws.handle, DRAW_OFFSET, LEFT_DRAW_COUNT, DRAW_STRIDE);
        } else {
            vkCmdDrawIndirectCount(cmd, indirect->draws.handle, DRAW_OFFSET, indirect->counts.handle,
                                   sizeof(uint32_t), MAX_DRAWS, DRAW_STRIDE);
        }
    } else {
        vkCmdDraw(cmd, 4, 2, 0, 0);
    }
    if (discard_draw) {
        vkCmdSetRasterizerDiscardEnable(cmd, VK_TRUE);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdSetRasterizerDiscardEnable(cmd, VK_FALSE);
    }
    if (capture) {
        capture->end(cmd, 0, 0, NULL, NULL);
        vkCmdEndQuery(cmd, capture->pool, 0);
    }
    if (pool)
        vkCmdEndQuery(cmd, pool, 0);

    if (split_rendering) {
        vkCmdEndRendering(cmd);
        const VkMemoryBarrier preserve = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 1, &preserve, 0, NULL, 0, NULL);
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        vkCmdBeginRendering(cmd, &rendering);
    }
    vkCmdSetScissor(cmd, 0, 1, &right);
    vkCmdSetPrimitiveTopology(cmd, restart ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    if (restart)
        vkCmdSetPrimitiveRestartEnable(cmd, VK_TRUE);
    vkCmdBindIndexBuffer(cmd, indices->buffer, indices->offset, indices->type);
    const VkDrawIndexedIndirectCommand *indexed = &indices->draw;
    select_counter(cmd, layout, fragment_set, split_counters ? 1 : 2);
    if (pool)
        vkCmdBeginQuery(cmd, pool, 1, 0);
    if (indirect && indirect->ordinary_counted) {
        vkCmdDrawIndexedIndirectCount(cmd, indirect->draws.handle, indirect->ordinary_indexed_offset, indirect->counts.handle,
                                      INDEXED_COUNT_OFFSET, indirect->ordinary_draw_count, DRAW_STRIDE);
    } else if (indirect && indirect->ordinary_draw_count) {
        vkCmdDrawIndexedIndirect(cmd, indirect->draws.handle, indirect->ordinary_indexed_offset, indirect->ordinary_draw_count, DRAW_STRIDE);
    } else if (indirect) {
        vkCmdDrawIndexed(cmd, indexed->indexCount, 1, indexed->firstIndex, indexed->vertexOffset, 0);
        vkCmdDrawIndexedIndirect(cmd, indirect->draws.handle, INDEXED_OFFSET, 1, DRAW_STRIDE);
        if (indirect->fixed_counts) {
            vkCmdDrawIndexedIndirect(cmd, indirect->draws.handle, INDEXED_OFFSET, 1, DRAW_STRIDE);
        } else {
            const uint32_t max_draws = restart ? 2 : 1;
            const VkDeviceSize zero_offset = INDEXED_OFFSET + (indirect->tagged ? DRAW_STRIDE : 0);
            vkCmdDrawIndexedIndirectCount(cmd, indirect->draws.handle, zero_offset, indirect->counts.handle,
                                          2 * sizeof(uint32_t), max_draws, DRAW_STRIDE);
            vkCmdDrawIndexedIndirectCount(cmd, indirect->draws.handle, INDEXED_OFFSET, indirect->counts.handle,
                                          3 * sizeof(uint32_t), max_draws, DRAW_STRIDE);
        }
    } else {
        vkCmdDrawIndexed(cmd, indexed->indexCount, indexed->instanceCount, indexed->firstIndex, indexed->vertexOffset, 0);
    }
    if (pool)
        vkCmdEndQuery(cmd, pool, 1);
    if (split_counters && fragment_set) {
        select_counter(cmd, layout, fragment_set, 3);
        vkCmdDrawIndexed(cmd, indexed->indexCount, 1, indexed->firstIndex, indexed->vertexOffset, 0);
    }
    vkCmdEndRendering(cmd);
}

struct draw_expectations {
    uint32_t vertices[COUNT];
    uint32_t primitives[COUNT + 1];
    uint32_t indexed_vertex_invocations_min;
};

static const struct draw_expectations *draw_expectations(int indirect, int restart, int ordinary_multidraw,
                                                         int ordinary_counted, uint32_t gpu_draw_count)
{
    static const struct draw_expectations direct_draws = {
        .vertices = { 8, 18, 0 }, .primitives = { 4, 6, 0, 2 }, .indexed_vertex_invocations_min = 9,
    };
    static const struct draw_expectations ordinary_multidraws = {
        .vertices = { 12, 24, 0 }, .primitives = { 6, 8, 0, 2 }, .indexed_vertex_invocations_min = 15,
    };
    static const struct draw_expectations indirect_draws = {
        .vertices = { 36, 42, 78 }, .primitives = { 18, 14, 32, 2 },
    };
    static const struct draw_expectations restart_draws = {
        .vertices = { 36, 9 * RESTART_VERTICES, 36 + 9 * RESTART_VERTICES },
        .primitives = { 18, 9 * RESTART_PRIMITIVES, 18 + 9 * RESTART_PRIMITIVES, 2 },
    };
    static const struct draw_expectations ordinary_counts[] = {
        { .primitives = { 0, 0, 0, 1 } },
        { .vertices = { 8, 9 }, .primitives = { 4, 3, 0, 1 }, .indexed_vertex_invocations_min = 9 },
        { .vertices = { 12, 12 }, .primitives = { 6, 4, 0, 1 }, .indexed_vertex_invocations_min = 12 },
        { .vertices = { 16, 18 }, .primitives = { 8, 6, 0, 1 }, .indexed_vertex_invocations_min = 18 },
    };
    if (ordinary_counted) {
        const uint32_t active = gpu_draw_count < ORDINARY_MULTIDRAW_COUNT ? gpu_draw_count : ORDINARY_MULTIDRAW_COUNT;
        return &ordinary_counts[active];
    }
    if (ordinary_multidraw)
        return &ordinary_multidraws;
    if (restart)
        return &restart_draws;
    return indirect ? &indirect_draws : &direct_draws;
}

static void verify_fragments(const uint32_t *fragment_counts, const struct draw_expectations *draws, int geometry, int tagged)
{
    for (unsigned slot = 0; slot <= COUNT; ++slot)
        printf(VULKAN_TEST_TAG " SHADER_FRAGMENTS slot=%u actual=%u expected=%u\n", slot, fragment_counts[slot],
               (geometry ? GEOMETRY_INVOCATIONS : 1) * 4 * draws->primitives[slot]);
    if (geometry) {
        const uint32_t (*per_geometry)[GEOMETRY_INVOCATIONS] = (const void *)(fragment_counts + COUNT + 1);
        const uint32_t (*halves)[2] = (const void *)(per_geometry + COUNT + 1);
        for (unsigned slot = 0; slot <= COUNT; ++slot)
            printf(VULKAN_TEST_TAG " GEOMETRY_FRAGMENTS slot=%u counts=%u,%u,%u expected=%u\n",
                   slot, per_geometry[slot][0], per_geometry[slot][1], per_geometry[slot][2],
                   4 * draws->primitives[slot]);
        for (unsigned slot = 0; slot <= COUNT; ++slot)
            printf(VULKAN_TEST_TAG " SPATIAL_FRAGMENTS slot=%u left=%u right=%u\n",
                   slot, halves[slot][0], halves[slot][1]);
        if (tagged) {
            const uint32_t (*tags)[3] = (const void *)(halves + COUNT + 1);
            const uint32_t expected_tags[COUNT + 1][3] = { { 72, 0, 0 }, { 0, 144, 0 }, { 72, 144, 0 }, { 0, 0, 0 } };
            for (unsigned slot = 0; slot <= COUNT; ++slot)
                printf(VULKAN_TEST_TAG " DRAW_TAGS slot=%u last_left=%u right=%u zero_count=%u\n",
                       slot, tags[slot][0], tags[slot][1], tags[slot][2]);
            require(!memcmp(tags, expected_tags, sizeof(expected_tags)), "draw-tag-coverage");
        }
        for (unsigned slot = 0; slot <= COUNT; ++slot)
            for (unsigned invocation = 0; invocation < GEOMETRY_INVOCATIONS; ++invocation)
                require(per_geometry[slot][invocation] == 4 * draws->primitives[slot], "geometry-fragments");
    }
    for (unsigned slot = 0; slot <= COUNT; ++slot)
        require(fragment_counts[slot] == (geometry ? GEOMETRY_INVOCATIONS : 1) * 4 * draws->primitives[slot],
                "actual-shader-counters");
}

static void verify_draw_index_fragments(const uint32_t *counters, bool empty, bool instance_batches)
{
    const uint32_t (*tags)[4] = (const void *)(counters + COUNT + 1);
    const uint32_t expected[][4] = {
        { 16, 8, instance_batches ? 16 : 8, 0 }, { 12, 4, instance_batches ? 12 : 8, 0 },
        { 0, 0, 0, 0 }, { 4, 0, 0, 0 },
    };
    for (unsigned slot = 0; slot <= COUNT; ++slot) {
        const uint32_t absent[4] = { 0 };
        const uint32_t *row = empty && slot < 2 ? absent : expected[slot];
        printf(VULKAN_TEST_TAG " DRAW_INDEX slot=%u values=%u,%u,%u unknown=%u\n",
               slot, tags[slot][0], tags[slot][1], tags[slot][2], tags[slot][3]);
        require(!memcmp(row, tags[slot], sizeof(absent)), "draw-index-per-slot");
    }
    if (instance_batches) {
        const uint32_t tail[] = { 8, 4, 0, 0 };
        require(!memcmp(tags + COUNT + 1, tail, sizeof(tail)), "last-instance-per-slot");
    }
}

static void verify_instance_batches(VkDevice device, VkQueryPool pool, const uint64_t (*gpu)[12])
{
    uint64_t rows[COUNT][12] = { { 0 } };
    const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    check(vkGetQueryPoolResults(device, pool, 0, COUNT, sizeof(rows), rows, sizeof(rows[0]), flags),
          "batched-instance-query");
    require(!memcmp(rows, gpu, sizeof(rows)), "batched-instances-host-gpu");
    const uint64_t vertices[] = { 12 + 4 * UINT64_C(262144), 12 + 3 * UINT64_C(262144) };
    const uint64_t primitives[] = { 6 + 2 * UINT64_C(262144), 4 + UINT64_C(262144) };
    const uint64_t fragments[] = { 40, 28 };
    for (unsigned i = 0; i < 2; ++i) {
        const uint64_t *result = rows[i];
        printf(VULKAN_TEST_TAG " INSTANCE_BATCH_STATS slot=%u vertices=%llu primitives=%llu vs=%llu fs=%llu ready=%llu\n",
               i, (unsigned long long)result[0], (unsigned long long)result[1],
               (unsigned long long)result[2], (unsigned long long)result[7], (unsigned long long)result[11]);
        require(result[0] == vertices[i] && result[1] == primitives[i] && result[2] == vertices[i] &&
                !result[3] && !result[4] && result[5] == primitives[i] && result[6] &&
                result[7] >= fragments[i] && !result[8] && !result[9] && !result[10] && result[11],
                "batched-instance-field-values");
    }
    require(rows[2][10] == 28 && rows[2][11], "batched-instance-suffix-compute");
    for (unsigned i = 0; i < 10; ++i)
        require(!rows[2][i], "batched-instance-suffix-empty-graphics");
}

static void verify_draw_index_overflow(VkDevice device, VkQueryPool pool, const uint64_t (*gpu)[12], bool emulated)
{
    uint64_t rows[COUNT][12] = { { 0 } };
    const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const VkResult result = vkGetQueryPoolResults(device, pool, 0, COUNT, sizeof(rows), rows, sizeof(rows[0]), flags);
    require(result == (emulated ? VK_NOT_READY : VK_SUCCESS), "draw-index-overflow-query-status");
    for (unsigned i = 0; i < COUNT; i++) {
        const uint64_t available = !emulated || i == 2;
        require(rows[i][11] == available && gpu[i][11] == available, "draw-index-overflow-availability");
        if (available)
            require(!memcmp(rows[i], gpu[i], sizeof(rows[i])), "draw-index-overflow-host-gpu");
    }
    require(rows[2][10] == 28, "draw-index-overflow-suffix-compute");
    printf(VULKAN_TEST_TAG " DRAW_INDEX_OVERFLOW availability=%d,%d,1\n", !emulated, !emulated);
}

static void verify_queries(VkDevice device, VkQueryPool pool, const void *readback,
                           const struct draw_expectations *draws, const uint32_t *fragment_counts,
                           int geometry_statistics, int geometry_output, int clipping_input, int clipping_output,
                           int discard_draw, int native)
{
    const uint64_t sentinel = UINT64_C(0xa5a5a5a5a5a5a5a5);
    const uint32_t output_column = 2 + geometry_statistics;
    const uint32_t clipping_column = output_column + geometry_output;
    const uint32_t clipped_column = clipping_column + clipping_input;
    const uint32_t fragment_column = clipped_column + clipping_output;
    const uint32_t cs_column = fragment_column + (fragment_counts != NULL);
    const uint32_t availability = cs_column + 1;
    uint64_t expected[COUNT][ROW] = { 0 };
    expected[2][cs_column] = 28;
    for (unsigned slot = 0; slot < COUNT; ++slot) {
        expected[slot][0] = draws->vertices[slot];
        expected[slot][1] = draws->primitives[slot];
        if (geometry_statistics)
            expected[slot][2] = GEOMETRY_INVOCATIONS * draws->primitives[slot];
        if (geometry_output)
            expected[slot][output_column] = (GEOMETRY_INVOCATIONS + 1) * draws->primitives[slot];
        if (clipping_input)
            expected[slot][clipping_column] = geometry_output ? expected[slot][output_column] : draws->primitives[slot];
        expected[slot][availability] = 1;
        expected[slot][availability + 1] = sentinel;
    }
    if (discard_draw) {
        expected[0][0] += 3;
        expected[0][1] += 1;
    }
    uint64_t cpu[COUNT][ROW];
    memset(cpu, 0xa5, sizeof(cpu));
    check(vkGetQueryPoolResults(device, pool, 0, COUNT, sizeof(cpu), cpu, sizeof(cpu[0]),
                               result_flags | VK_QUERY_RESULT_64_BIT), "read-queries");
    for (unsigned slot = 0; slot < COUNT; ++slot) {
        printf(VULKAN_TEST_TAG " COUNTS slot=%u vertices=%llu primitives=%llu compute=%llu\n",
               slot, (unsigned long long)cpu[slot][0], (unsigned long long)cpu[slot][1],
               (unsigned long long)cpu[slot][cs_column]);
        if (geometry_statistics)
            printf(VULKAN_TEST_TAG " GEOMETRY slot=%u actual=%llu expected=%llu\n",
                   slot, (unsigned long long)cpu[slot][2], (unsigned long long)expected[slot][2]);
        if (geometry_output)
            printf(VULKAN_TEST_TAG " GEOMETRY_OUTPUT_QUERY slot=%u actual=%llu expected=%llu\n",
                   slot, (unsigned long long)cpu[slot][output_column],
                   (unsigned long long)expected[slot][output_column]);
        if (clipping_input) {
            // Vulkan lets native implementations run or skip clipping under rasterizer discard.
            if (native && discard_draw && slot == 0 &&
                cpu[slot][clipping_column] == expected[slot][clipping_column] + 1)
                ++expected[slot][clipping_column];
            printf(VULKAN_TEST_TAG " CLIPPING_INPUT_QUERY slot=%u actual=%llu expected=%llu\n", slot,
                   (unsigned long long)cpu[slot][clipping_column], (unsigned long long)expected[slot][clipping_column]);
        }
        if (clipping_output) {
            // The original triangles cover samples. The added clipped triangles may contribute differently.
            const uint64_t full_screen = (uint64_t)GEOMETRY_INVOCATIONS * draws->primitives[slot];
            // The Venus reducer triangulates each full-screen triangle into two.
            const uint64_t minimum = native ? full_screen : 2 * full_screen;
            const uint64_t value = cpu[slot][clipped_column];
            printf(VULKAN_TEST_TAG " CLIPPING_OUTPUT_QUERY slot=%u actual=%llu minimum=%llu\n",
                   slot, (unsigned long long)value, (unsigned long long)minimum);
            require(value >= minimum && (native || value <= minimum + draws->primitives[slot]), "clipping-output-range");
            expected[slot][clipped_column] = value;
        }
        if (fragment_counts) {
            printf(VULKAN_TEST_TAG " FRAGMENTS slot=%u query=%llu shader_atomic=%u\n",
                   slot, (unsigned long long)cpu[slot][fragment_column], fragment_counts[slot]);
            /* Native Vulkan counters may also include helper invocations. */
            require(native ? cpu[slot][fragment_column] >= fragment_counts[slot] :
                             cpu[slot][fragment_column] == fragment_counts[slot], "fragment-query-coverage");
            expected[slot][fragment_column] = cpu[slot][fragment_column];
        }
    }
    const uint64_t (*wide)[ROW] = (const void *)((const uint8_t *)readback + WIDE);
    const uint32_t (*narrow)[ROW] = (const void *)((const uint8_t *)readback + COPY32);
    int match = 1;
    for (unsigned slot = 0; slot < COUNT; ++slot) {
        for (unsigned stat = 0; stat <= availability + 1; ++stat) {
            const int available = stat == availability;
            const uint64_t want = expected[slot][stat];
            if ((available ? !!cpu[slot][stat] : cpu[slot][stat]) == want &&
                (available ? !!wide[slot][stat] : wide[slot][stat]) == want &&
                (available ? !!narrow[slot][stat] : narrow[slot][stat]) == (uint32_t)want)
                continue;
            printf(VULKAN_TEST_TAG " QUERY_MISMATCH slot=%u field=%u kind=%s cpu=%llx gpu64=%llx gpu32=%x expected=%llx\n",
                   slot, stat, stat < availability ? "statistic" : available ? "available" : "padding",
                   (unsigned long long)cpu[slot][stat], (unsigned long long)wide[slot][stat],
                   narrow[slot][stat], (unsigned long long)want);
            match = 0;
        }
    }
    require(match, "query-results");
}

static void copy_pixels(VkCommandBuffer cmd, VkImage target, VkBuffer readback, VkDeviceSize offset)
{
    const VkImageMemoryBarrier image = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &image);
    const VkBufferImageCopy copy = { .bufferOffset = offset,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { WIDTH, HEIGHT, 1 } };
    vkCmdCopyImageToBuffer(cmd, target, image.newLayout, readback, 1, &copy);
}

static void verify_pixels(const uint8_t *pixels, int fragment, int cleared, int suffix_marker, bool instance_batches)
{
    for (unsigned pixel = 0; pixel < WIDTH * HEIGHT; ++pixel) {
        const uint8_t magenta[] = { 255, 0, 255, 255 };
        const uint8_t discarded[] = { 0, 0, 0, 0 };
        const uint8_t cyan[] = { 0, 255, 255, 255 };
        const bool empty = cleared && (!suffix_marker || pixel % WIDTH < WIDTH / 2);
        const uint8_t *exposed = instance_batches && pixel % WIDTH < WIDTH / 2 ? cyan : magenta;
        const uint8_t *expected_color = empty || (fragment && pixel % 2) ? discarded : exposed;
        const uint8_t *actual = pixels + 4 * pixel;
        if (memcmp(actual, expected_color, sizeof(magenta))) {
            printf(VULKAN_TEST_TAG " PIXEL_MISMATCH index=%u rgba=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                   pixel, actual[0], actual[1], actual[2], actual[3],
                   expected_color[0], expected_color[1], expected_color[2], expected_color[3]);
            require(0, "rendered-color");
        }
    }
}

static void write_indices(void *data, unsigned width)
{
    const unsigned separators[] = { 0, 6, 7, 63, 64, 126, 130 };
    const uint32_t marker = width == 2 ? UINT16_MAX : UINT32_MAX;
    memset(data, 0, (2 + RESTART_INDICES) * width);
    for (unsigned i = 0; i < RESTART_INDICES; ++i) {
        const uint32_t value = i % 3;
        memcpy((uint8_t *)data + (2 + i) * width, &value, width);
    }
    for (size_t i = 0; i < sizeof(separators) / sizeof(separators[0]); ++i)
        memcpy((uint8_t *)data + (2 + separators[i]) * width, &marker, width);
}

static void submit_commands(VkQueue queue, VkCommandBuffer cmd, int submit2)
{
    if (submit2) {
        const VkCommandBufferSubmitInfo command = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
            .commandBuffer = cmd, .deviceMask = 1 };
        const VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .commandBufferInfoCount = 1, .pCommandBufferInfos = &command };
        check(vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE), "submit2");
    } else {
        const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1, .pCommandBuffers = &cmd };
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    }
}

static void verify_ordinary_vertex_queries(VkDevice device, VkQueryPool pool, const struct draw_expectations *expected,
                                          const void *gpu_results, int geometry, int counted)
{
    enum { IA_VERTICES, IA_PRIMITIVES, VS_INVOCATIONS, GS_INVOCATIONS, GS_PRIMITIVES,
           CLIP_INVOCATIONS, CLIP_PRIMITIVES, FS_INVOCATIONS, TCS_PATCHES, TES_INVOCATIONS,
           CS_INVOCATIONS, AVAILABILITY };
    uint64_t results[COUNT][AVAILABILITY + 1] = { { 0 } };
    /* All commands are complete. Avoid WAIT so a regressed publication fails
     * immediately instead of waiting for an availability mark that never arrives. */
    const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const VkResult status = vkGetQueryPoolResults(device, pool, 0, COUNT, sizeof(results), results, sizeof(results[0]), flags);
    printf(VULKAN_TEST_TAG " ORDINARY_QUERY status=%d availability=%llu,%llu,%llu ia=%llu,%llu vs=%llu,%llu cs=%llu\n",
           status, (unsigned long long)results[0][AVAILABILITY], (unsigned long long)results[1][AVAILABILITY],
           (unsigned long long)results[2][AVAILABILITY], (unsigned long long)results[0][IA_VERTICES],
           (unsigned long long)results[1][IA_VERTICES], (unsigned long long)results[0][VS_INVOCATIONS],
           (unsigned long long)results[1][VS_INVOCATIONS], (unsigned long long)results[2][CS_INVOCATIONS]);
    printf(VULKAN_TEST_TAG " ORDINARY_FRAGMENTS fs=%llu,%llu\n",
           (unsigned long long)results[0][FS_INVOCATIONS], (unsigned long long)results[1][FS_INVOCATIONS]);
    check(status, "ordinary-query-completed");
    require(!memcmp(results, gpu_results, sizeof(results)), "ordinary-host-device-query-results");
    require(results[0][AVAILABILITY] && results[1][AVAILABILITY] && results[2][AVAILABILITY], "ordinary-query-availability");
    for (unsigned slot = 0; slot < 2; slot++) {
        const uint64_t invocations = geometry ? GEOMETRY_INVOCATIONS * (uint64_t)expected->primitives[slot] : 0;
        /* TEST_GS_OUTPUT emits a zero-area primitive on the first invocation. */
        const uint64_t emitted = geometry ? invocations + expected->primitives[slot] : 0;
        require(results[slot][IA_VERTICES] == expected->vertices[slot] &&
                results[slot][IA_PRIMITIVES] == expected->primitives[slot], "ordinary-input-assembly");
        if (geometry)
            printf(VULKAN_TEST_TAG " ORDINARY_GEOMETRY slot=%u invocations=%llu emitted=%llu clip=%llu,%llu fs=%llu\n",
                   slot, (unsigned long long)results[slot][GS_INVOCATIONS],
                   (unsigned long long)results[slot][GS_PRIMITIVES],
                   (unsigned long long)results[slot][CLIP_INVOCATIONS],
                   (unsigned long long)results[slot][CLIP_PRIMITIVES],
                   (unsigned long long)results[slot][FS_INVOCATIONS]);
        require(results[slot][GS_INVOCATIONS] == invocations && results[slot][GS_PRIMITIVES] == emitted,
                "ordinary-geometry-invocations-and-output");
        require(results[slot][CLIP_INVOCATIONS] == (geometry ? emitted : expected->primitives[slot]) &&
                results[slot][CLIP_PRIMITIVES] >= (geometry ? invocations : expected->primitives[slot]),
                "ordinary-clipping");
        if (expected->primitives[slot])
            require(results[slot][FS_INVOCATIONS] >= WIDTH * HEIGHT / 2, "ordinary-fragment-invocations");
        else
            require(!results[slot][FS_INVOCATIONS], "ordinary-empty-fragment-invocations");
        require(!results[slot][TCS_PATCHES] && !results[slot][TES_INVOCATIONS] &&
                !results[slot][CS_INVOCATIONS], "ordinary-inactive-graphics-fields");
    }
    if (counted) {
        /* Each indexed triangle uses three distinct vertices. */
        require(results[0][VS_INVOCATIONS] == expected->vertices[0] &&
                results[1][VS_INVOCATIONS] == expected->vertices[1], "counted-vertex-invocations");
    } else {
        /* Indexed vertices may be reused within a draw and instance. */
        require(results[0][VS_INVOCATIONS] >= expected->vertices[0] &&
                results[1][VS_INVOCATIONS] >= expected->indexed_vertex_invocations_min, "ordinary-vertex-invocations");
    }
    require(results[2][CS_INVOCATIONS] == 28, "ordinary-compute-invocations");
    for (unsigned field = 0; field < CS_INVOCATIONS; ++field)
        require(!results[2][field], "ordinary-inactive-compute-fields");
}

int main(int argc, char **argv)
{
    const char *geometry_shader = getenv("WINETONG_IA_GEOMETRY_SPV");
    const int geometry = geometry_shader && *geometry_shader;
    const char *submit2_option = getenv("WINETONG_IA_SUBMIT2");
    const int submit2 = submit2_option && !strcmp(submit2_option, "1");
    const char *split_option = getenv("WINETONG_IA_SPLIT_RENDERING");
    const int split_rendering = split_option && !strcmp(split_option, "1");
    const char *tag_option = getenv("WINETONG_IA_TAG_DRAWS");
    const char *fixed_count_option = getenv("WINETONG_IA_FIXED_DRAW_COUNTS");
    const char *capture_option = getenv("WINETONG_IA_GEOMETRY_XFB");
    const int capture_geometry = capture_option && !strcmp(capture_option, "1");
    const char *output_option = getenv("WINETONG_IA_GEOMETRY_OUTPUT_QUERY");
    const int geometry_output = output_option && !strcmp(output_option, "1");
    const char *clip_option = getenv("WINETONG_IA_CLIPPING_INPUT_QUERY");
    const int clipping_input = clip_option && !strcmp(clip_option, "1");
    const char *clipped_option = getenv("WINETONG_IA_CLIPPING_OUTPUT_QUERY");
    const int clipping_output = clipped_option && !strcmp(clipped_option, "1");
    const int geometry_statistics = geometry && !clipping_output;
    const char *discard_option = getenv("WINETONG_IA_DISCARD_DRAW");
    const int discard_draw = discard_option && !strcmp(discard_option, "1");
    require(argc == 5 || argc == 6,
            "usage: venus-ia-statistics native|trial VERTEX.spv FRAGMENT.spv COMPUTE.spv "
            "[indirect|restart16|restart32|fragment|fragment-direct|fragment-raw|fragment-compact|"
            "fragment-raw-compact|ordinary-vs|ordinary-vs-indirect|ordinary-vs-byte-count|"
            "ordinary-vs-byte-count-capability|ordinary-vs-multidraw|ordinary-vs-indirect-count|ordinary-vs-large-indirect-count]");
    const char *profile = argc == 6 ? argv[5] : "direct";
    const int ordinary_byte_count = !strcmp(profile, "ordinary-vs-byte-count");
    const int byte_count_capability = !strcmp(profile, "ordinary-vs-byte-count-capability");
    const int ordinary_multidraw = !strcmp(profile, "ordinary-vs-multidraw");
    const bool large_counted = !strcmp(profile, "ordinary-vs-large-indirect-count");
    const char *index_mode = getenv("WINETONG_IA_DRAW_INDEX");
    const bool draw_index = index_mode && *index_mode;
    const bool emulated_overflow = draw_index && !strcmp(index_mode, "overflow");
    const bool instance_batches = draw_index && !strcmp(index_mode, "instance-batches");
    const char *attribute_option = getenv("WINETONG_IA_INSTANCE_ATTRIBUTES");
    const bool instance_attributes = attribute_option && !strcmp(attribute_option, "1");
    require(!instance_attributes || instance_batches, "instance-attribute-profile");
    const bool draw_index_overflow = instance_batches || emulated_overflow ||
        (draw_index && !strcmp(index_mode, "overflow-reference"));
    require(!draw_index || (large_counted && !geometry && (!strcmp(index_mode, "1") || draw_index_overflow)),
            "draw-index-profile");
    const int ordinary_counted = large_counted || !strcmp(profile, "ordinary-vs-indirect-count");
    const uint32_t max_draw_count = large_counted ? LARGE_DRAW_COUNT : ORDINARY_MULTIDRAW_COUNT;
    unsigned long gpu_draw_count = 0;
    if (ordinary_counted) {
        const char *count_option = getenv("WINETONG_IA_GPU_DRAW_COUNT");
        char *end;
        require(count_option && *count_option, "WINETONG_IA_GPU_DRAW_COUNT");
        gpu_draw_count = strtoul(count_option, &end, 10);
        require(!*end && gpu_draw_count <= (large_counted ? LARGE_COUNT_EXCESS : 5), "valid-gpu-draw-count");
    }
    require(!draw_index_overflow || gpu_draw_count == 129,
            "draw-index-overflow-count");
    require(!draw_index || !gpu_draw_count || gpu_draw_count == 129, "draw-index-count");
    const int ordinary_indirect = ordinary_byte_count || ordinary_multidraw || ordinary_counted ||
                                  !strcmp(profile, "ordinary-vs-indirect");
    const int ordinary_vs = ordinary_indirect || byte_count_capability || !strcmp(profile, "ordinary-vs");
    const int enable_xfb = capture_geometry || geometry_output || clipping_input || ordinary_vs;
    const int raw = !strcmp(profile, "fragment-raw") || !strcmp(profile, "fragment-raw-compact");
    const int tagged = (raw || !strcmp(profile, "fragment")) && geometry && tag_option && !strcmp(tag_option, "1");
    const int single_draws = raw && fixed_count_option && !strcmp(fixed_count_option, "single");
    const int fixed_counts = single_draws || (raw && fixed_count_option && !strcmp(fixed_count_option, "1"));
    const int compact = !strcmp(profile, "fragment-compact") || !strcmp(profile, "fragment-raw-compact");
    unsigned index_width = 0;
    const int indirect = !ordinary_vs && strcmp(profile, "direct") != 0 && strcmp(profile, "fragment-direct") != 0;
    if (!strcmp(profile, "restart16"))
        index_width = 2;
    if (!strcmp(profile, "restart32"))
        index_width = 4;
    const int fragment = large_counted || raw || compact || !strcmp(profile, "fragment") || !strcmp(profile, "fragment-direct");
    require(!capture_geometry || (tagged && single_draws), "geometry-capture-profile");
    require(!geometry_output || (geometry && !raw), "geometry-output-profile");
    require(!clipping_input || (!raw && (!geometry || geometry_output)), "clipping-input-profile");
    require(!clipping_output || (clipping_input && geometry_output), "clipping-output-profile");
    require(!discard_draw || (clipping_input && !indirect && !geometry), "discard-profile");
    require(!indirect || fragment || index_width || !strcmp(profile, "indirect"), "draw-mode");
    uint32_t active_count = gpu_draw_count;
    if (large_counted)
        active_count = (gpu_draw_count != 0) + (gpu_draw_count > 64) + (gpu_draw_count > 128);
    const struct draw_expectations *expected =
        draw_expectations(indirect, index_width != 0, ordinary_multidraw, ordinary_counted, active_count);
    printf(VULKAN_TEST_TAG " PLAN profile=%s tracked=%d geometry=%d submit2=%d split=%d tagged=%d fixed=%d single=%d primitives=%u,%u,%u\n",
           profile, !raw, geometry, submit2, split_rendering, tagged, fixed_counts, single_draws,
           expected->primitives[0], expected->primitives[1], expected->primitives[2]);
    const int native = !strcmp(argv[1], "native");
    require(native || !strcmp(argv[1], "trial"), "mode");
    require(!ordinary_vs || (native && !discard_draw), "ordinary-query-profile");
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, NULL), "device-count");
    require(count == 1, "one-device");
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical");
    if (ordinary_counted) {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(physical, &properties);
        require(properties.limits.maxDrawIndirectCount >= max_draw_count &&
                properties.limits.maxDrawIndirectCount >= gpu_draw_count, "counted-draw-device-limit");
        printf(VULKAN_TEST_TAG " COUNTED_DRAWS gpu_count=%lu max_draw_count=%u\n",
               gpu_draw_count, max_draw_count);
    }
    if (ordinary_byte_count || byte_count_capability) {
        VkPhysicalDeviceTransformFeedbackPropertiesEXT xfb_properties = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 properties = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
            .pNext = &xfb_properties };
        vkGetPhysicalDeviceProperties2(physical, &properties);
        printf(VULKAN_TEST_TAG " BYTE_COUNT_CAPABILITY transformFeedbackDraw=%u\n",
               xfb_properties.transformFeedbackDraw);
        if (byte_count_capability) {
            vkDestroyInstance(instance, NULL);
            return xfb_properties.transformFeedbackDraw != VK_FALSE;
        }
        require(xfb_properties.transformFeedbackDraw, "transform-feedback-draw");
    }
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(physical, &features);
    require(features.pipelineStatisticsQuery == (VkBool32)native, "statistics-profile");
    uint32_t family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-memory");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    const VkQueueFlags flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    while (family < count && (families[family].queueFlags & flags) != flags)
        ++family;
    free(families);
    require(family < count, "graphics-compute-queue");

    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT };
    VkPhysicalDeviceSynchronization2Features synchronization2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,
        .pNext = enable_xfb ? &xfb : NULL };
    VkPhysicalDeviceDynamicRenderingFeatures dynamic = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
        .pNext = submit2 ? (void *)&synchronization2 : enable_xfb ? (void *)&xfb : NULL };
    VkPhysicalDeviceVulkan12Features vk12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    vk12.pNext = &dynamic;
    VkPhysicalDeviceVulkan11Features vk11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &vk12,
    };
    VkPhysicalDeviceFeatures2 available = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = draw_index ? (void *)&vk11 : &vk12,
    };
    vkGetPhysicalDeviceFeatures2(physical, &available);
    require(!draw_index || vk11.shaderDrawParameters, "draw-index-feature");
    vk11 = (VkPhysicalDeviceVulkan11Features) {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &vk12,
        .shaderDrawParameters = draw_index,
    };
    require(!indirect || (available.features.multiDrawIndirect && (fixed_counts || vk12.drawIndirectCount)),
            "draw-indirect-features");
    require(!ordinary_multidraw || available.features.multiDrawIndirect, "ordinary-multidraw-feature");
    require(dynamic.dynamicRendering && (!submit2 || synchronization2.synchronization2), "submission-features");
    const VkBool32 draw_indirect_count = vk12.drawIndirectCount;
    require(!ordinary_counted || draw_indirect_count, "counted-draw-feature");
    vk12 = (VkPhysicalDeviceVulkan12Features) {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = (void *)&dynamic,
        .drawIndirectCount = (indirect || ordinary_counted) && draw_indirect_count };
    require(!(fragment || ordinary_vs) || available.features.fragmentStoresAndAtomics, "fragment-atomics");
    require(!(geometry || ordinary_vs) || available.features.geometryShader, "geometry-shader");
    require(!ordinary_vs || (available.features.drawIndirectFirstInstance && available.features.tessellationShader),
            "d3d11-ordinary-query-features");
    require(!enable_xfb || xfb.transformFeedback, "transform-feedback");
    xfb.geometryStreams = VK_FALSE;
    const VkPhysicalDeviceFeatures enabled = {
        .pipelineStatisticsQuery = native, .multiDrawIndirect = indirect || ordinary_multidraw,
        .fragmentStoresAndAtomics = fragment || ordinary_vs,
        .geometryShader = geometry || ordinary_vs, .drawIndirectFirstInstance = ordinary_vs,
        .tessellationShader = ordinary_vs };
    const char *xfb_extension = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    const VkDeviceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = draw_index ? (void *)&vk11 : &vk12,
        .enabledExtensionCount = enable_xfb, .ppEnabledExtensionNames = enable_xfb ? &xfb_extension : NULL,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &enabled };
    VkDevice device;
    check(vkCreateDevice(physical, &create, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    struct geometry_capture capture = { 0 };
    if (capture_geometry) {
        capture.output = create_buffer(physical, device, GS_CAPTURE_BYTES, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
        capture.bind = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT");
        capture.begin = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT");
        capture.end = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT");
        require(capture.bind && capture.begin && capture.end, "transform-feedback-entrypoints");
        const VkQueryPoolCreateInfo query = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, .queryCount = 1 };
        check(vkCreateQueryPool(device, &query, NULL, &capture.pool), "geometry-output-query");
    }

    const VkQueryPoolCreateInfo stats = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = COUNT,
        .pipelineStatistics = ordinary_vs ? (VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT << 1) - 1 :
                             (VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT |
                              (geometry_statistics ? VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT : 0) |
                              (geometry_output ? VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT : 0) |
                              (clipping_input ? VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT : 0) |
                              (clipping_output ? VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT : 0) |
                              (fragment ? VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT : 0)) };
    VkQueryPool pool = VK_NULL_HANDLE;
    if (!raw)
        check(vkCreateQueryPool(device, &stats, NULL, &pool), "statistics-pool");
    const struct fragment_counter counter = fragment ? create_fragment_counter(physical, device, geometry, draw_index, instance_batches) :
                                                     (struct fragment_counter) { 0 };
    const VkPushConstantRange push = { .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = fragment, .pSetLayouts = fragment ? &counter.layout : NULL,
        .pushConstantRangeCount = fragment, .pPushConstantRanges = fragment ? &push : NULL };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "pipeline-layout");
    const VkPipeline graphics = make_graphics(device, layout, argv[2], argv[3], geometry ? geometry_shader : NULL,
                                              index_width != 0, discard_draw, instance_attributes);
    const VkPipeline compute = pool ? make_compute(device, layout, argv[4]) : VK_NULL_HANDLE;

    const struct target target = create_target(physical, device, color_format, (VkExtent3D){WIDTH, HEIGHT, 1});
    const struct target capture_target = capture_geometry ?
        create_target(physical, device, color_format, (VkExtent3D){WIDTH, HEIGHT, 1}) : (struct target){ 0 };
    const uint16_t index_data[] = { 0, 1, 2, 2, 1, 0 };
    const size_t index_size = index_width ? (RESTART_INDICES + 2) * index_width : sizeof(index_data);
    const struct buffer indices = create_buffer(physical, device, index_size,
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | (index_width ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : 0));
    const struct index_input index = {
        .buffer = indices.handle, .offset = index_width,
        .type = index_width == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16,
        .draw = { index_width ? RESTART_INDICES : ordinary_counted ? 3 : 6, 3,
                  index_width ? 1 : 0, index_width ? 1 : 0, 0 },
    };
    if (index_width)
        write_indices(indices.data, index_width);
    else
        memcpy(indices.data, index_data, sizeof(index_data));
    const VkDeviceSize instance_offset = sizeof(struct instance_attribute);
    struct buffer instance_data = { 0 };
    if (instance_attributes) {
        const VkDeviceSize size = instance_offset * (INSTANCE_ATTRIBUTE_COUNT + 1);
        instance_data = create_buffer(physical, device, size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        memset(instance_data.data, 0xa5, size);
        struct instance_attribute *attributes = instance_data.data;
        for (uint32_t i = 0; i < INSTANCE_ATTRIBUTE_COUNT; ++i)
            attributes[i + 1].value = (uint16_t)(i ^ 0x397b);
    }
    const VkDispatchIndirectCommand dispatch = { 3, 2, 1 };
    const struct buffer args = create_buffer(physical, device, sizeof(dispatch), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    memcpy(args.data, &dispatch, sizeof(dispatch));
    const VkDeviceSize query_size = ordinary_vs ? COUNT * 12 * sizeof(uint64_t) :
        capture_geometry ? GS_QUERY_OFFSET + 2 * sizeof(uint64_t) : QUERY_BYTES;
    const struct buffer readback = create_buffer(physical, device, query_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    memset(readback.data, 0xa5, query_size);
    const VkDeviceSize image_size = capture_geometry ? 2 * IMAGE_BYTES : IMAGE_BYTES;
    const struct buffer pixel_readback = create_buffer(physical, device, image_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    memset(pixel_readback.data, 0xa5, image_size);
    struct indirect_draws draw_commands = { .tagged = tagged, .fixed_counts = fixed_counts,
        .single_draws = single_draws,
        .ordinary_draw_count = ordinary_multidraw || ordinary_counted ? max_draw_count : (uint32_t)ordinary_indirect,
        .ordinary_counted = ordinary_counted, .gpu_draw_count = gpu_draw_count, .large_counted = large_counted,
        .draw_index_overflow = draw_index_overflow,
        .ordinary_indexed_offset = large_counted ? DRAW_OFFSET + max_draw_count * DRAW_STRIDE : INDEXED_OFFSET,
        .last_left = compact ? 2 : LEFT_DRAW_COUNT - 1 };
    if (ordinary_byte_count) {
        draw_commands.draw_byte_count =
            (PFN_vkCmdDrawIndirectByteCountEXT)vkGetDeviceProcAddr(device, "vkCmdDrawIndirectByteCountEXT");
        require(draw_commands.draw_byte_count != NULL, "transform-feedback-draw-entrypoint");
    }
    if (indirect || ordinary_indirect) {
        const VkBufferUsageFlags usage = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
            (ordinary_indirect && !ordinary_counted ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : 0);
        const VkBufferUsageFlags count_usage = usage |
            (ordinary_byte_count ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT : 0);
        const uint32_t slots = draw_commands.ordinary_draw_count ? draw_commands.ordinary_draw_count :
                               index_width || tagged ? 2 : 1;
        const size_t size = draw_commands.ordinary_indexed_offset + slots * DRAW_STRIDE;
        draw_commands.draws = create_buffer(physical, device, size, usage);
        draw_commands.counts = create_buffer(physical, device, 4 * sizeof(uint32_t), count_usage);
        memset(draw_commands.draws.data, 0, size);
        memset(draw_commands.counts.data, 0, 4 * sizeof(uint32_t));
    }

    const VkCommandPoolCreateInfo commands_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandPool commands;
    check(vkCreateCommandPool(device, &commands_info, NULL, &commands), "commands");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commands, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "cmd");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    if (pool)
        vkCmdResetQueryPool(cmd, pool, 0, COUNT);
    if (capture_geometry)
        vkCmdResetQueryPool(cmd, capture.pool, 0, 1);
    if (indirect || ordinary_indirect)
        write_draw_commands(cmd, &draw_commands, &index.draw, index_width != 0);
    if (instance_attributes)
        vkCmdBindVertexBuffers(cmd, INSTANCE_ATTRIBUTE_BINDING, 1, &instance_data.handle, &instance_offset);
    render(cmd, pool, graphics, capture_geometry ? capture_target : target,
           &index, indirect || ordinary_indirect ? &draw_commands : NULL, index_width != 0, layout,
           counter.set, 1, split_rendering, capture_geometry ? &capture : NULL, discard_draw);
    const VkQueryResultFlags xfb_flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT;
    if (capture_geometry) {
        vkCmdCopyQueryPoolResults(cmd, capture.pool, 0, 1, readback.handle, GS_QUERY_OFFSET, 2 * sizeof(uint64_t), xfb_flags);
        copy_pixels(cmd, capture_target.image, pixel_readback.handle, IMAGE_BYTES);
    }

    if (pool) {
        vkCmdBeginQuery(cmd, pool, 2, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute);
        vkCmdDispatch(cmd, 1, 1, 1);
        vkCmdDispatchIndirect(cmd, args.handle, 0);
    }
    if (indirect) {
        const VkMemoryBarrier rendered = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0, 1, &rendered, 0, NULL, 0, NULL);
        render(cmd, VK_NULL_HANDLE, graphics, target, &index, &draw_commands, index_width != 0, layout, counter.set, 0,
               split_rendering, NULL, 0);
        /* The recorded draws have consumed these parameters. Overwrite the
         * count buffer before the query ends to check the per-draw snapshots. */
        const VkMemoryBarrier consumed = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &consumed, 0, NULL, 0, NULL);
        vkCmdFillBuffer(cmd, draw_commands.counts.handle, 0, VK_WHOLE_SIZE, 0);
        if (index_width) {
            /* Replace the first restart separator after drawing, before EndQuery. */
            const uint32_t zero = 0;
            vkCmdUpdateBuffer(cmd, indices.handle, 2 * index_width, sizeof(zero), &zero);
        }
    }
    if (pool)
        vkCmdEndQuery(cmd, pool, 2);
    if (ordinary_vs) {
        const VkMemoryBarrier completed = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &completed, 0, NULL, 0, NULL);
        vkCmdCopyQueryPoolResults(cmd, pool, 0, COUNT, readback.handle, 0, 12 * sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    } else if (pool) {
        vkCmdCopyQueryPoolResults(cmd, pool, 0, COUNT, readback.handle, WIDE, ROW * sizeof(uint64_t),
                                  result_flags | VK_QUERY_RESULT_64_BIT);
        vkCmdCopyQueryPoolResults(cmd, pool, 0, COUNT, readback.handle, COPY32, ROW * sizeof(uint32_t), result_flags);
    }

    copy_pixels(cmd, target.image, pixel_readback.handle, 0);
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | (fragment ? VK_ACCESS_SHADER_WRITE_BIT : 0),
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | (fragment ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : 0),
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);

    check(vkEndCommandBuffer(cmd), "end");
    submit_commands(queue, cmd, submit2);
    check(vkQueueWaitIdle(queue), "wait");
    const uint8_t *pixels = pixel_readback.data;
    if (ordinary_vs && geometry) {
        const uint8_t magenta[4] = { 255, 0, 255, 255 };
        unsigned colored = 0;
        for (unsigned pixel = 0; pixel < WIDTH * HEIGHT; ++pixel)
            colored += !memcmp(pixels + 4 * pixel, magenta, sizeof(magenta));
        printf(VULKAN_TEST_TAG " ORDINARY_GEOMETRY_PIXELS magenta=%u expected=%u\n",
               colored, WIDTH * HEIGHT);
    }
    if (capture_geometry) {
        uint64_t output[2];
        check(vkGetQueryPoolResults(device, capture.pool, 0, 1, sizeof(output), output, sizeof(output), xfb_flags),
              "get-geometry-output");
        const uint64_t needed = expected->primitives[0] * (GEOMETRY_INVOCATIONS + 1);
        printf(VULKAN_TEST_TAG " GEOMETRY_OUTPUT written=%llu needed=%llu expected=%llu\n",
               (unsigned long long)output[0], (unsigned long long)output[1], (unsigned long long)needed);
        require(output[0] == 1 && output[1] == needed &&
                !memcmp(output, (const char *)readback.data + GS_QUERY_OFFSET, sizeof(output)), "geometry-output");
        require(!memcmp(pixels, pixels + IMAGE_BYTES, IMAGE_BYTES), "capture-pixels");
        printf(VULKAN_TEST_TAG " GEOMETRY_OUTPUT_PIXELS matched=%d\n", WIDTH * HEIGHT);
    }
    if (large_counted) {
        for (unsigned i = 0; i < WIDTH * HEIGHT; ++i)
            printf(VULKAN_TEST_TAG " COUNTED_PIXEL index=%u rgba=%u,%u,%u,%u\n", i,
                   pixels[i * 4], pixels[i * 4 + 1], pixels[i * 4 + 2], pixels[i * 4 + 3]);
    }
    if (instance_batches) {
        const uint32_t *counters = counter.buffer.data;
        const uint32_t (*tags)[4] = (const void *)(counters + COUNT + 1);
        const uint32_t *tail = tags[COUNT + 1];
        printf(VULKAN_TEST_TAG " INSTANCE_BATCH_APP fragments=%u,%u last_instance_fragments=%u,%u\n",
               counters[0], counters[1], tail[0], tail[1]);
        verify_instance_batches(device, pool, readback.data);
    } else if (draw_index_overflow)
        verify_draw_index_overflow(device, pool, readback.data, emulated_overflow);
    else if (ordinary_vs)
        verify_ordinary_vertex_queries(device, pool, expected, readback.data, geometry, ordinary_counted);
    else if (pool)
        verify_queries(device, pool, readback.data, expected, counter.buffer.data,
                       geometry_statistics, geometry_output, clipping_input, clipping_output, discard_draw, native);
    if (fragment) {
        struct draw_expectations visible = *expected;
        if (instance_batches) {
            visible.primitives[0] += 2;
            visible.primitives[1] += 1;
        }
        verify_fragments(counter.buffer.data, &visible, geometry, tagged);
    }
    if (draw_index)
        verify_draw_index_fragments(counter.buffer.data, !gpu_draw_count, instance_batches);
    verify_pixels(pixels, fragment, ordinary_counted && !gpu_draw_count, large_counted, instance_batches);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf(VULKAN_TEST_TAG " PASS device=%s native=%d indirect=%d pixels=%d restart_width=%u fragment=%d instance_attributes=%u\n",
           properties.deviceName, native, indirect || ordinary_indirect, WIDTH * HEIGHT, index_width * 8, fragment,
           instance_attributes);

    vkDestroyPipeline(device, compute, NULL);
    vkDestroyPipeline(device, graphics, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyQueryPool(device, pool, NULL);
    vkDestroyQueryPool(device, capture.pool, NULL);
    vkDestroyCommandPool(device, commands, NULL);
    vkDestroyImageView(device, target.view, NULL);
    vkDestroyImage(device, target.image, NULL);
    vkFreeMemory(device, target.memory, NULL);
    vkDestroyImageView(device, capture_target.view, NULL);
    vkDestroyImage(device, capture_target.image, NULL);
    vkFreeMemory(device, capture_target.memory, NULL);
    if (fragment) {
        vkDestroyDescriptorPool(device, counter.pool, NULL);
        vkDestroyDescriptorSetLayout(device, counter.layout, NULL);
    }
    const struct buffer buffers[] = { readback, pixel_readback, indices, args, draw_commands.draws, draw_commands.counts,
                                      counter.buffer, capture.output, instance_data };
    for (unsigned i = 0; i < sizeof(buffers) / sizeof(buffers[0]); ++i) {
        if (!buffers[i].handle)
            continue;
        vkUnmapMemory(device, buffers[i].memory);
        vkDestroyBuffer(device, buffers[i].handle, NULL);
        vkFreeMemory(device, buffers[i].memory, NULL);
    }
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
