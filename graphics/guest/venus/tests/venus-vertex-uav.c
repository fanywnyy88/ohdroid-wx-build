/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_VK_VERTEX_UAV_ERROR"
#include "vulkan-render-test.h"
#include "vn_vertex_replay.h"
#include <stdbool.h>
#include <stddef.h>

enum { WIDTH = 16, HEIGHT = 8, PIXEL_BYTES = 4, UAV_STRIDE = 16 };
enum { VERTICES = 6, INSTANCES = 2, FIRST_VERTEX = 3, FIRST_INSTANCE = 2 };
enum { FIRST_INDEX = 1, VERTEX_OFFSET = -2, UNIQUE_INDICES = 5 };
enum { RESTART_COUNT = 10, STRIP_WIDTH = 4 };
enum { INVOCATIONS = VERTICES * INSTANCES, UAV_WORDS = 1 + (FIRST_INSTANCE + INSTANCES) * UAV_STRIDE };
static const uint32_t draw_args[] = { VERTICES, INSTANCES, FIRST_VERTEX, FIRST_INSTANCE };
static const uint8_t clear_color[] = { 5, 6, 7, 8 };

struct input_vertex {
    float x, y;
    uint8_t unorm[2];
    int16_t signed_value;
};

struct input_indices {
    uint16_t short_indices[2 + 2 * RESTART_COUNT];
    uint32_t long_indices[2 + 2 * RESTART_COUNT];
};

static const VkVertexInputBindingDescription input_bindings[] = {
    { 0, sizeof(struct input_vertex), VK_VERTEX_INPUT_RATE_VERTEX },
    { 1, sizeof(uint16_t), VK_VERTEX_INPUT_RATE_INSTANCE },
};
static const VkVertexInputAttributeDescription input_attributes[] = {
    { 0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(struct input_vertex, x) },
    { 1, 0, VK_FORMAT_R8G8_UNORM, offsetof(struct input_vertex, unorm) },
    { 2, 0, VK_FORMAT_R16_SINT, offsetof(struct input_vertex, signed_value) },
    { 3, 1, VK_FORMAT_R16_UINT, 0 },
};
static const VkPipelineVertexInputStateCreateInfo vertex_input = {
    .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = input_bindings,
    .vertexAttributeDescriptionCount = 4, .pVertexAttributeDescriptions = input_attributes,
};

struct test {
    VkDevice device;
    VkQueue queue;
    VkCommandBuffer cmd;
    VkDescriptorSet sets[2];
    VkDescriptorSet second_set;
    uint32_t set_count;
    VkPipelineLayout layout;
    VkShaderStageFlags stages;
    struct target color;
    struct buffer uav;
    struct buffer second_uav;
    struct buffer pixels;
    VkPipeline compute;
    VkPipeline capture;
    struct buffer vertices, instances;
    struct buffer indices, indirect_args;
    VkIndexType index_type;
    VkBuffer capture_buffer;
    VkDeviceSize capture_offset, capture_size;
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind_xfb;
    PFN_vkCmdBeginTransformFeedbackEXT begin_xfb;
    PFN_vkCmdEndTransformFeedbackEXT end_xfb;
    bool dxvk;
    bool attributes;
    bool restart, empty, repeat_indexed, indirect_restart;
    const char *mode;
    struct vn_vertex_replay_draw draw;
};

static VkPipeline create_graphics(const struct test *test, VkShaderModule vertex, VkShaderModule fragment,
                                  bool discard, VkFormat format)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment, .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo input = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = test->restart ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        .primitiveRestartEnable = test->restart };
    const VkViewport viewport = { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 };
    const VkRect2D scissor = { .extent = { WIDTH, HEIGHT } };
    const VkPipelineViewportStateCreateInfo views = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .lineWidth = 1, .rasterizerDiscardEnable = discard };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineColorBlendAttachmentState write = { .colorWriteMask = 15 };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &write };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = discard ? 0 : 1, .pColorAttachmentFormats = discard ? NULL : &format };
    const VkDynamicState state = test->attributes ? VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE : VK_DYNAMIC_STATE_SCISSOR;
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 1, .pDynamicStates = &state };
    const VkGraphicsPipelineCreateInfo create = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering, .stageCount = discard ? 1 : 2,
        .pStages = stages, .pVertexInputState = test->attributes && !test->capture ? &vertex_input : &input,
        .pInputAssemblyState = &assembly, .pViewportState = &views,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pColorBlendState = &blend, .layout = test->layout,
        .pDynamicState = test->second_set || (test->attributes && !test->capture) ? &dynamic : NULL };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(test->device, VK_NULL_HANDLE, 1, &create, NULL, &pipeline), "graphics-pipeline");
    return pipeline;
}

static VkPipeline create_capture(const struct test *test, VkShaderModule vertex)
{
    const VkPipelineShaderStageCreateInfo stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex, .pName = "main" };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .lineWidth = 1, .rasterizerDiscardEnable = VK_TRUE };
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    const VkDynamicState state = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 1, .pDynamicStates = &state };
    const VkGraphicsPipelineCreateInfo create = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering, .stageCount = 1,
        .pStages = &stage, .pVertexInputState = &vertex_input, .pInputAssemblyState = &assembly,
        .pRasterizationState = &raster, .pDynamicState = &dynamic, .layout = test->layout };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(test->device, VK_NULL_HANDLE, 1, &create, NULL, &pipeline), "input-capture-pipeline");
    return pipeline;
}

static void bind_inputs(const struct test *test)
{
    const VkBuffer buffers[] = { test->vertices.handle, test->instances.handle };
    const VkDeviceSize offsets[] = { sizeof(struct input_vertex), sizeof(uint16_t) };
    const VkDeviceSize strides[] = { sizeof(struct input_vertex), sizeof(uint16_t) };
    vkCmdBindVertexBuffers2(test->cmd, 0, 2, buffers, offsets, NULL, strides);
}

static void bind_indices(const struct test *test)
{
    const unsigned skipped = 1 + (test->empty ? RESTART_COUNT : 0);
    const VkDeviceSize offset = test->index_type == VK_INDEX_TYPE_UINT16 ?
        offsetof(struct input_indices, short_indices) + skipped * sizeof(uint16_t) :
        offsetof(struct input_indices, long_indices) + skipped * sizeof(uint32_t);
    vkCmdBindIndexBuffer(test->cmd, test->indices.handle, offset, test->index_type);
}

static void draw_indexed(const struct test *test)
{
    bind_indices(test);
    vkCmdDrawIndexed(test->cmd, test->draw.vertex_count, test->draw.instance_count,
                     FIRST_INDEX, VERTEX_OFFSET, test->draw.first_instance);
}

static void record_input_capture(const struct test *test)
{
    const VkCommandBuffer cmd = test->cmd;
    const VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = { .extent = { 1, 1 } }, .layerCount = 1 };
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, test->capture);
    bind_inputs(test);
    test->bind_xfb(cmd, 0, 1, &test->capture_buffer, &test->capture_offset, &test->capture_size);
    test->begin_xfb(cmd, 0, 0, NULL, NULL);
    if (test->draw.indexed)
        draw_indexed(test);
    else
        vkCmdDraw(cmd, test->draw.vertex_count, test->draw.instance_count, test->draw.first_vertex, test->draw.first_instance);
    test->end_xfb(cmd, 0, 0, NULL, NULL);
    vkCmdEndRendering(cmd);
    const VkBufferMemoryBarrier capture = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = test->capture_buffer, .offset = test->capture_offset, .size = test->capture_size };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, NULL, 1, &capture, 0, NULL);
}

static void record_vertex_replay(const struct test *test)
{
    const VkCommandBuffer cmd = test->cmd;
    if (test->capture)
        record_input_capture(test);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, test->compute);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, test->layout, 0, test->set_count, test->sets, 0, NULL);
    if (!test->dxvk && !test->attributes)
        vkCmdPushConstants(cmd, test->layout, test->stages, 0, sizeof(draw_args), draw_args);
    const unsigned local = VN_VERTEX_REPLAY_LOCAL_SIZE;
    vkCmdDispatch(cmd, (test->draw.vertex_count + local - 1) / local, test->draw.instance_count, 1);
    const VkMemoryBarrier exports = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                         0, 1, &exports, 0, NULL, 0, NULL);
}

static void record_case(const struct test *test, VkPipeline graphics, bool discard)
{
    const VkCommandBuffer cmd = test->cmd;
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkResetCommandBuffer(cmd, 0), "reset");
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    if (test->indirect_restart) {
        const VkDrawIndexedIndirectCommand args[] = {
            { test->draw.vertex_count, test->draw.instance_count, FIRST_INDEX, VERTEX_OFFSET, test->draw.first_instance },
            { 0, test->draw.instance_count, FIRST_INDEX, VERTEX_OFFSET, test->draw.first_instance },
            { test->draw.vertex_count, test->draw.instance_count, FIRST_INDEX, VERTEX_OFFSET, test->draw.first_instance },
        };
        vkCmdUpdateBuffer(cmd, test->indirect_args.handle, sizeof(uint32_t), sizeof(args), args);
        const VkMemoryBarrier ready = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             0, 1, &ready, 0, NULL, 0, NULL);
    }
    VkImageMemoryBarrier image = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = discard ? VK_ACCESS_TRANSFER_READ_BIT : 0, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = discard ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .image = test->color.image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cmd, discard ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &image);
    VkRenderingAttachmentInfo attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = test->color.view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    for (unsigned i = 0; i < PIXEL_BYTES; ++i)
        attachment.clearValue.color.uint32[i] = clear_color[i];
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = { .extent = { WIDTH, HEIGHT } }, .layerCount = 1, .colorAttachmentCount = 1,
        .pColorAttachments = &attachment };
    vkCmdBeginRendering(cmd, &rendering);
    if (test->compute || discard) {
        vkCmdEndRendering(cmd);
        if (test->compute)
            record_vertex_replay(test);
        if (discard) {
            rendering.colorAttachmentCount = 0;
            rendering.pColorAttachments = NULL;
        } else {
            image.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            image.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            image.oldLayout = image.newLayout;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &image);
            attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        vkCmdBeginRendering(cmd, &rendering);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, graphics);
    if (test->attributes && !test->capture)
        bind_inputs(test);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, test->layout, 0, test->set_count, test->sets, 0, NULL);
    if (!test->dxvk && !test->attributes)
        vkCmdPushConstants(cmd, test->layout, test->stages, 0, sizeof(draw_args), draw_args);
    if (test->second_set) {
        const VkRect2D full = { .extent = { WIDTH, HEIGHT } };
        vkCmdSetScissor(cmd, 0, 1, &full);
    }
    if (test->indirect_restart) {
        bind_indices(test);
        vkCmdDrawIndexedIndirect(cmd, test->indirect_args.handle, sizeof(uint32_t), 3,
                                 sizeof(VkDrawIndexedIndirectCommand));
    } else if (test->draw.indexed && !test->capture)
        draw_indexed(test);
    else
        vkCmdDraw(cmd, test->draw.vertex_count, test->draw.instance_count,
                  test->draw.indexed ? 0 : test->draw.first_vertex, test->draw.first_instance);
    if (test->repeat_indexed && !test->indirect_restart)
        vkCmdDrawIndexed(cmd, test->draw.vertex_count, test->draw.instance_count,
                         FIRST_INDEX, VERTEX_OFFSET, test->draw.first_instance);
    if (test->second_set && !discard) {
        const VkRect2D left = { .extent = { WIDTH / 2, HEIGHT } };
        vkCmdSetScissor(cmd, 0, 1, &left);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, test->layout, 0, 1, &test->second_set, 0, NULL);
        vkCmdDraw(cmd, 3, 1, test->draw.first_vertex + test->draw.vertex_count, test->draw.first_instance);
    }
    vkCmdEndRendering(cmd);
    image.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    image.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &image);
    const VkBufferImageCopy copy = {
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { WIDTH, HEIGHT, 1 } };
    vkCmdCopyImageToBuffer(cmd, test->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, test->pixels.handle, 1, &copy);
    const VkMemoryBarrier readback = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkPipelineStageFlags writer = test->compute ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_VERTEX_SHADER_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | writer, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &readback, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
}

static unsigned check_case(const struct test *test, bool discard)
{
    const uint32_t *uav = test->uav.data;
    const uint8_t *pixels = test->pixels.data;
    const uint32_t count = test->restart ?
        (test->empty ? 0 : VERTICES * (test->repeat_indexed ? 2 : 1)) :
        test->draw.vertex_count * test->draw.instance_count;
    const uint32_t minimum_count = test->draw.indexed && !test->compute && !strcmp(test->mode, "input-native") ?
        (test->restart ? count : UNIQUE_INDICES * test->draw.instance_count) : count;
    unsigned storage_wrong = uav[0] < minimum_count || uav[0] > count;
    uint32_t seen = 0;
    for (unsigned i = 0; i < UAV_WORDS - 1; ++i) {
        const unsigned vertex = i % UAV_STRIDE;
        const bool active = test->dxvk ? i < count :
            !test->empty && i / UAV_STRIDE >= FIRST_INSTANCE &&
            i / UAV_STRIDE < FIRST_INSTANCE + test->draw.instance_count && vertex >= FIRST_VERTEX &&
            vertex < FIRST_VERTEX + (test->draw.indexed && !test->restart ? UNIQUE_INDICES : VERTICES);
        const uint32_t value = uav[1 + i];
        if (active && value >= 1 && value <= uav[0] && value <= count && !(seen & (1u << value)))
            seen |= 1u << value;
        else
            storage_wrong += active || value != 0;
    }
    unsigned pixels_wrong = 0;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < WIDTH; ++x) {
            const unsigned instance = x / (WIDTH / INSTANCES);
            const unsigned diagonal = x % (WIDTH / INSTANCES) + y + 1;
            const unsigned ticket = uav[1 + UAV_STRIDE * (FIRST_INSTANCE + instance) + FIRST_VERTEX];
            const uint8_t draw_color[] = { ticket, 42, 17, 255 };
            const uint8_t *actual = pixels + (y * WIDTH + x) * PIXEL_BYTES;
            if (test->restart) {
                const bool right = x >= WIDTH - STRIP_WIDTH;
                const bool in_strip = right || x < STRIP_WIDTH;
                const unsigned edge = x % STRIP_WIDTH + y + 1;
                const unsigned provoking = FIRST_VERTEX + (right ? 3 : 0);
                const uint8_t strip_color[] = { uav[1 + UAV_STRIDE * FIRST_INSTANCE + provoking], 42, 17, 255 };
                const bool renders = !discard && !test->empty && in_strip;
                if (!renders || edge != STRIP_WIDTH)
                    pixels_wrong += memcmp(actual, renders && edge < STRIP_WIDTH ? strip_color : clear_color,
                                           PIXEL_BYTES) != 0;
                continue;
            }
            if (test->dxvk) {
                const uint8_t dxvk_color[] = { test->second_set && x < WIDTH / 2 ? 17 : 18,
                    x >= WIDTH / 2 ? 43 : 42, y >= HEIGHT / 2 ? 18 : 17, 255 };
                pixels_wrong += memcmp(actual, discard ? clear_color : dxvk_color, PIXEL_BYTES) != 0;
                continue;
            }
            // Ignore the diagonal itself, where the rasterizer's edge rule chooses coverage.
            if (discard || diagonal != HEIGHT)
                pixels_wrong += memcmp(actual, !discard && diagonal < HEIGHT ? draw_color : clear_color, PIXEL_BYTES) != 0;
        }
    }
    const unsigned index_bits = test->draw.indexed ? (test->index_type == VK_INDEX_TYPE_UINT16 ? 16 : 32) : 0;
    printf("WINETONG_VK_VERTEX_UAV_RESULT mode=%s raster=%s counter=%u storage_wrong=%u pixels_wrong=%u "
           "index_bits=%u restart=%u empty=%u\n", test->mode, discard ? "discard" : "draw",
           uav[0], storage_wrong, pixels_wrong, index_bits, test->restart, test->empty);
    if (test->second_set && !discard) {
        const uint32_t *second = test->second_uav.data;
        unsigned second_wrong = second[0] != 3, mask = 0;
        for (unsigned i = 1; i < UAV_WORDS; ++i) {
            const uint32_t value = second[i];
            if (i <= 3 && value >= 1 && value <= 3)
                mask |= 1u << value;
            else
                second_wrong += i <= 3 || value != 0;
        }
        second_wrong += mask != 0xe;
        printf("WINETONG_VK_VERTEX_UAV_SECOND counter=%u wrong=%u\n", second[0], second_wrong);
        storage_wrong += second_wrong;
    }
    return storage_wrong + pixels_wrong;
}

static void destroy_buffer(VkDevice dev, struct buffer buffer)
{
    vkUnmapMemory(dev, buffer.memory);
    vkDestroyBuffer(dev, buffer.handle, NULL);
    vkFreeMemory(dev, buffer.memory, NULL);
}

int main(int argc, char **argv)
{
    const bool manual = argc == 5 && !strcmp(argv[1], "replay");
    const bool indirect_restart = argc == 5 && !strcmp(argv[4], "indirect-restart");
    const bool restart = indirect_restart || (argc == 5 && !strcmp(argv[4], "restart"));
    const bool indexed = restart || (argc == 5 && !strcmp(argv[4], "indexed"));
    const bool input_args = argc == 4 || indexed;
    const bool input_capture = input_args && !strcmp(argv[1], "input-replay");
    const bool input_driver = input_args && !strcmp(argv[1], "input-driver");
    const bool attributes = input_capture || input_driver || (input_args && !strcmp(argv[1], "input-native"));
    const bool enable_xfb = input_capture || input_driver;
    const bool lowered = input_capture || (argc == 4 && !strcmp(argv[1], "dxvk-replay"));
    const bool driver = argc == 4 && !strcmp(argv[1], "dxvk-driver");
    const bool dxvk = !attributes && (lowered || driver || (argc == 4 && !strcmp(argv[1], "dxvk-native")));
    const bool replay = manual || lowered;
    require(manual || attributes || dxvk || (argc == 4 && !strcmp(argv[1], "native")),
            "usage-mode-vertex-fragment-[compute]");
    require(!indexed || attributes, "indexed-mode");
    require(!restart || !input_capture, "restart-driver-or-native");
    struct vn_vertex_replay_shaders converted = { 0 };
    if (lowered) {
#ifdef WINETONG_VENUS_VERTEX_REPLAY
        VkShaderModuleCreateInfo source = read_shader_code(argv[2]);
        check(vn_vertex_replay_lower(&source, "main", 1, 0, false, &converted), "lower-vertex");
        free((void *)source.pCode);
        printf("WINETONG_VK_VERTEX_UAV_LOWER words_per_vertex=%u\n", converted.words_per_vertex);
        require(converted.words_per_vertex == (attributes ? 5u : 9u), "replay-output-layout");
        require(converted.input_words_per_vertex == (attributes ? 6u : 0u), "replay-input-layout");
#else
        require(false, "vertex-converter-unavailable");
#endif
    }
    const VkApplicationInfo api = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo create_instance = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &api };
    VkInstance instance;
    check(vkCreateInstance(&create_instance, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumerate = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (enumerate == VK_SUCCESS || enumerate == VK_INCOMPLETE), "physical");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT };
    VkPhysicalDeviceVulkan13Features v13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = enable_xfb ? &xfb : NULL };
    VkPhysicalDeviceVulkan12Features v12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &v13 };
    VkPhysicalDeviceVulkan11Features v11 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &v12 };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = dxvk ? (void *)&v11 : &v13 };
    vkGetPhysicalDeviceFeatures2(physical, &features);
    printf("WINETONG_VK_VERTEX_UAV_CAP mode=%s gpu=%s vertex_stores=%u\n", argv[1], props.deviceName,
           features.features.vertexPipelineStoresAndAtomics);
    require(v13.dynamicRendering && (replay || features.features.vertexPipelineStoresAndAtomics), "features");
    const bool indirect_first_instance = indirect_restart || (restart && input_driver);
    require(!indirect_first_instance || features.features.drawIndirectFirstInstance, "indirect-first-instance");
    require(!indirect_restart || features.features.multiDrawIndirect, "multi-draw-indirect");
    if (dxvk) {
        require(v12.vulkanMemoryModel && v11.shaderDrawParameters && features.features.shaderClipDistance &&
                features.features.shaderCullDistance, "dxvk-features");
        v11 = (VkPhysicalDeviceVulkan11Features) { .sType = v11.sType, .pNext = &v12, .shaderDrawParameters = true };
        v12 = (VkPhysicalDeviceVulkan12Features) { .sType = v12.sType, .pNext = &v13, .vulkanMemoryModel = true };
    }
    require(!enable_xfb || xfb.transformFeedback, "transform-feedback-feature");
    xfb.geometryStreams = VK_FALSE;
    v13 = (VkPhysicalDeviceVulkan13Features) { .sType = v13.sType, .dynamicRendering = VK_TRUE,
        .pNext = enable_xfb ? &xfb : NULL };
    features.features = (VkPhysicalDeviceFeatures) { .vertexPipelineStoresAndAtomics = !replay,
        .shaderClipDistance = dxvk, .shaderCullDistance = dxvk, .drawIndirectFirstInstance = indirect_first_instance,
        .multiDrawIndirect = indirect_restart };
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    const VkQueueFlags flags = VK_QUEUE_GRAPHICS_BIT | (replay ? VK_QUEUE_COMPUTE_BIT : 0);
    uint32_t family = 0;
    while (family < count && (families[family].queueFlags & flags) != flags)
        ++family;
    free(families);
    require(family < count, "queue-family");
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const char *xfb_name = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    const VkDeviceCreateInfo create_device = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
        .enabledExtensionCount = enable_xfb, .ppEnabledExtensionNames = enable_xfb ? &xfb_name : NULL };
    struct test test = { .stages = VK_SHADER_STAGE_VERTEX_BIT | (replay ? VK_SHADER_STAGE_COMPUTE_BIT : 0),
        .dxvk = dxvk, .attributes = attributes, .mode = argv[1], .set_count = lowered ? 2 : 1,
        .restart = restart, .repeat_indexed = indirect_restart || (restart && input_driver),
        .indirect_restart = indirect_restart,
        .draw = { .vertex_count = restart ? RESTART_COUNT : VERTICES, .instance_count = dxvk || restart ? 1 : INSTANCES,
            .first_vertex = indexed ? (uint32_t)VERTEX_OFFSET : FIRST_VERTEX,
            .first_instance = FIRST_INSTANCE, .indexed = indexed, .base_instance = FIRST_INSTANCE } };
    check(vkCreateDevice(physical, &create_device, NULL, &test.device), "device");
    VkDevice dev = test.device;
    if (input_capture) {
        test.bind_xfb = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(dev, "vkCmdBindTransformFeedbackBuffersEXT");
        test.begin_xfb = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(dev, "vkCmdBeginTransformFeedbackEXT");
        test.end_xfb = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(dev, "vkCmdEndTransformFeedbackEXT");
        require(test.bind_xfb && test.begin_xfb && test.end_xfb, "transform-feedback-entrypoints");
    }
    vkGetDeviceQueue(dev, family, 0, &test.queue);
    VkCommandPool cmdpool;
    const VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family };
    check(vkCreateCommandPool(dev, &pool, NULL, &cmdpool), "command-pool");
    const VkCommandBufferAllocateInfo cmd = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = cmdpool, .commandBufferCount = 1 };
    check(vkAllocateCommandBuffers(dev, &cmd, &test.cmd), "command-buffer");

    const VkFormat format = VK_FORMAT_R8G8B8A8_UINT;
    test.color = create_target(physical, dev, format, (VkExtent3D) { WIDTH, HEIGHT, 1 });
    test.uav = create_buffer(physical, dev, UAV_WORDS * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    test.pixels = create_buffer(physical, dev, WIDTH * HEIGHT * PIXEL_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    struct buffer outputs = { 0 };
    if (lowered) {
        const uint32_t invocations = test.draw.vertex_count * test.draw.instance_count;
        test.capture_offset = sizeof(test.draw) + invocations * converted.words_per_vertex * sizeof(uint32_t);
        if (input_capture)
            test.capture_size = invocations * (converted.input_words_per_vertex + 1) * sizeof(uint32_t);
        const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            (input_capture ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT : 0);
        outputs = create_buffer(physical, dev, test.capture_offset + test.capture_size, usage);
        test.capture_buffer = outputs.handle;
        memcpy(outputs.data, &test.draw, sizeof(test.draw));
    } else if (manual) {
        outputs = create_buffer(physical, dev, INVOCATIONS * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    }
    if (attributes) {
        const uint32_t vertex_count = 1 + FIRST_VERTEX + VERTICES;
        const uint32_t instance_count = 1 + FIRST_INSTANCE + INSTANCES;
        test.vertices = create_buffer(physical, dev, vertex_count * sizeof(struct input_vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        test.instances = create_buffer(physical, dev, instance_count * sizeof(uint16_t), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        struct input_vertex *vertices = test.vertices.data;
        uint16_t *instances = test.instances.data;
        for (unsigned i = 0; i < VERTICES; ++i) {
            const uint32_t index = FIRST_VERTEX + i;
            vertices[1 + index] = (struct input_vertex) {
                .x = -1 + (int)(i % 3 == 1) + (i >= 3 ? 4 : 0),
                .y = i % 3 == 2 ? 1 : -1,
                .unorm = { 32 + index, 250 - index },
                .signed_value = -13 * (int)index,
            };
            if (restart) {
                vertices[1 + index].x = (i >= 3 ? 0.5f : -1.0f) + (i % 3 == 1 ? 0.5f : 0.0f);
                vertices[1 + index].y = i % 3 == 2 ? 0.0f : -1.0f;
            }
        }
        for (unsigned i = 0; i < INSTANCES; ++i) {
            const uint32_t index = FIRST_INSTANCE + i;
            instances[1 + index] = 2 * index + 5;
        }
    }
    if (indexed) {
        const uint32_t vertex_order[] = { 0, 1, 2, 3, 3, 4 };
        const uint32_t strip_order[] = {
            UINT32_MAX, 0, 1, 2, UINT32_MAX, UINT32_MAX, 3, 4, 5, UINT32_MAX,
        };
        test.indices = create_buffer(physical, dev, sizeof(struct input_indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        struct input_indices *indices = test.indices.data;
        *indices = (struct input_indices) { 0 };
        for (unsigned i = 0; i < test.draw.vertex_count; ++i) {
            const uint32_t ordinal = restart ? strip_order[i] : vertex_order[i];
            const uint32_t index = ordinal == UINT32_MAX ? UINT32_MAX : FIRST_VERTEX - VERTEX_OFFSET + ordinal;
            indices->short_indices[2 + i] = (uint16_t)index;
            indices->long_indices[2 + i] = index;
            if (restart) {
                indices->short_indices[2 + RESTART_COUNT + i] = UINT16_MAX;
                indices->long_indices[2 + RESTART_COUNT + i] = UINT32_MAX;
            }
        }
    }
    if (indirect_restart)
        test.indirect_args = create_buffer(physical, dev, sizeof(uint32_t) + 3 * sizeof(VkDrawIndexedIndirectCommand),
            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const uint32_t bindings_count = replay ? 2 : 1;
    const VkDescriptorSetLayoutBinding bindings[] = {
        { .binding = dxvk ? 961 : 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
          .stageFlags = replay ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_VERTEX_BIT },
        { .binding = lowered ? 0 : 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
          .stageFlags = test.stages },
    };
    const VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = lowered ? 1 : bindings_count, .pBindings = bindings };
    VkDescriptorSetLayout set_layouts[2];
    check(vkCreateDescriptorSetLayout(dev, &set_info, NULL, &set_layouts[0]), "set-layout");
    if (lowered) {
        VkDescriptorSetLayoutCreateInfo exports = set_info;
        exports.pBindings = &bindings[1];
        check(vkCreateDescriptorSetLayout(dev, &exports, NULL, &set_layouts[1]), "export-set-layout");
    }
    const VkPushConstantRange constants = { .stageFlags = test.stages, .size = sizeof(draw_args) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = test.set_count, .pSetLayouts = set_layouts,
        .pushConstantRangeCount = dxvk || attributes ? 0 : 1, .pPushConstantRanges = dxvk || attributes ? NULL : &constants };
    check(vkCreatePipelineLayout(dev, &layout_info, NULL, &test.layout), "pipeline-layout");
    const VkDescriptorPoolSize size = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = bindings_count + driver };
    const VkDescriptorPoolCreateInfo desc_pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = test.set_count + driver, .poolSizeCount = 1, .pPoolSizes = &size };
    VkDescriptorPool desc_pool;
    check(vkCreateDescriptorPool(dev, &desc_pool_info, NULL, &desc_pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = desc_pool, .descriptorSetCount = test.set_count, .pSetLayouts = set_layouts };
    check(vkAllocateDescriptorSets(dev, &allocate, test.sets), "descriptor-set");
    const VkDescriptorBufferInfo buffers[] = {
        { .buffer = test.uav.handle, .range = VK_WHOLE_SIZE }, { .buffer = outputs.handle, .range = VK_WHOLE_SIZE },
    };
    VkWriteDescriptorSet writes[2];
    for (unsigned i = 0; i < bindings_count; ++i)
        writes[i] = (VkWriteDescriptorSet) { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = test.sets[lowered ? i : 0], .dstBinding = bindings[i].binding,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &buffers[i] };
    vkUpdateDescriptorSets(dev, bindings_count, writes, 0, NULL);
    if (driver) {
        test.second_uav = create_buffer(physical, dev, UAV_WORDS * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        check(vkAllocateDescriptorSets(dev, &allocate, &test.second_set), "second-descriptor-set");
        const VkDescriptorBufferInfo second = { .buffer = test.second_uav.handle, .range = VK_WHOLE_SIZE };
        writes[0].dstSet = test.second_set;
        writes[0].pBufferInfo = &second;
        vkUpdateDescriptorSets(dev, 1, writes, 0, NULL);
    }

    VkShaderModule vert;
    if (lowered) {
        check(vkCreateShaderModule(dev, &converted.vertex, NULL, &vert), "lowered-vertex-module");
        free((void *)converted.vertex.pCode);
    } else {
        vert = load_shader(dev, argv[2]);
    }
    const VkShaderModule frag = load_shader(dev, argv[3]);
    if (input_capture) {
        VkShaderModule module;
        check(vkCreateShaderModule(dev, &converted.capture, NULL, &module), "lowered-capture-module");
        test.capture = create_capture(&test, module);
        vkDestroyShaderModule(dev, module, NULL);
    }
    free((void *)converted.capture.pCode);
    if (replay) {
        VkShaderModule module;
        if (lowered) {
            check(vkCreateShaderModule(dev, &converted.compute, NULL, &module), "lowered-compute-module");
            free((void *)converted.compute.pCode);
        } else {
            module = load_shader(dev, argv[4]);
        }
        const VkComputePipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                       .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" }, .layout = test.layout };
        check(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &info, NULL, &test.compute), "compute-pipeline");
        vkDestroyShaderModule(dev, module, NULL);
    }
    unsigned errors = 0;
    const unsigned cases_per_type = restart ? 4 : 2;
    for (unsigned i = 0; i < (indexed ? 2 : 1) * cases_per_type; ++i) {
        const bool discard = i % 2 != 0;
        test.index_type = i < cases_per_type ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        test.empty = restart && i % cases_per_type >= 2;
        VkPipeline pipeline = create_graphics(&test, vert, frag, discard, format);
        record_case(&test, pipeline, discard);
        const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1, .pCommandBuffers = &test.cmd };
        const unsigned submissions = (driver || input_driver) && !discard ? 2 : 1;
        for (unsigned n = 0; n < submissions; ++n) {
            memset(test.uav.data, 0, UAV_WORDS * sizeof(uint32_t));
            if (driver)
                memset(test.second_uav.data, 0, UAV_WORDS * sizeof(uint32_t));
            check(vkQueueSubmit(test.queue, 1, &submit, VK_NULL_HANDLE), "submit");
            check(vkQueueWaitIdle(test.queue), "wait");
            errors += check_case(&test, discard);
        }
        vkDestroyPipeline(dev, pipeline, NULL);
    }
    if (driver) {
        check(vkResetCommandBuffer(test.cmd, 0), "reset-before-trim");
        vkTrimCommandPool(dev, cmdpool, 0);
        destroy_buffer(dev, test.second_uav);
    }
    if (replay) {
        vkDestroyPipeline(dev, test.compute, NULL);
        destroy_buffer(dev, outputs);
    }
    if (attributes) {
        vkDestroyPipeline(dev, test.capture, NULL);
        destroy_buffer(dev, test.instances);
        destroy_buffer(dev, test.vertices);
    }
    if (indexed)
        destroy_buffer(dev, test.indices);
    if (indirect_restart)
        destroy_buffer(dev, test.indirect_args);
    vkDestroyShaderModule(dev, frag, NULL);
    vkDestroyShaderModule(dev, vert, NULL);
    vkDestroyDescriptorPool(dev, desc_pool, NULL);
    vkDestroyPipelineLayout(dev, test.layout, NULL);
    for (unsigned i = 0; i < test.set_count; ++i)
        vkDestroyDescriptorSetLayout(dev, set_layouts[i], NULL);
    destroy_buffer(dev, test.pixels);
    destroy_buffer(dev, test.uav);
    vkDestroyImageView(dev, test.color.view, NULL);
    vkDestroyImage(dev, test.color.image, NULL);
    vkFreeMemory(dev, test.color.memory, NULL);
    vkDestroyCommandPool(dev, cmdpool, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
    return errors != 0;
}
