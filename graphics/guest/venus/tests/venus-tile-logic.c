/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_VK_TILE_LOGIC_ERROR"
#include "vulkan-render-test.h"
#include <stdbool.h>

enum { WIDTH = 4, HEIGHT = 4, OP_COUNT = 16, PIXEL_BYTES = 4 };
static const uint32_t truth[OP_COUNT] = { 0x0, 0x8, 0x4, 0xc, 0x2, 0xa, 0x6, 0xe,
                                         0x1, 0x9, 0x5, 0xd, 0x3, 0xb, 0x7, 0xf };
static const uint8_t initial[] = { 0x81, 0x24, 0xb5, 0xef };
static const uint8_t first[] = { 0x36, 0x81, 0xca, 0x12 };
static const uint8_t second[] = { 0xe5, 0xac, 0x43, 0xb7 };

static uint8_t apply_logic(unsigned table, uint8_t source, uint8_t dest)
{
    uint8_t result = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        unsigned pair = (((source >> bit) & 1u) << 1) | ((dest >> bit) & 1u);
        result |= ((table >> pair) & 1u) << bit;
    }
    return result;
}

static VkPipeline create_pipeline(VkDevice dev, VkPipelineLayout layout, VkShaderModule vertex,
                                  VkShaderModule fragment, VkFormat format, bool tile, VkLogicOp op)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment, .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo vertices = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkViewport viewport = { 0, 0, WIDTH, HEIGHT, 0, 1 };
    const VkRect2D scissor = { {0, 0}, {WIDTH, HEIGHT} };
    const VkPipelineViewportStateCreateInfo viewports = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineColorBlendAttachmentState attachment = {
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT };
    const VkPipelineColorBlendStateCreateInfo output = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .logicOpEnable = !tile, .logicOp = op, .attachmentCount = 1, .pAttachments = &attachment };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &format };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &vertices,
        .pInputAssemblyState = &assembly, .pViewportState = &viewports,
        .pRasterizationState = &raster, .pMultisampleState = &samples,
        .pColorBlendState = &output, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "pipeline");
    return pipeline;
}

static unsigned check_format(VkPhysicalDevice physical, VkDevice dev, VkQueue queue, VkCommandBuffer cmd,
                             VkPipelineLayout layout, VkShaderModule vertex, VkShaderModule fragment,
                             VkFormat format, bool tile)
{
    const bool integer = format == VK_FORMAT_R8G8B8A8_UINT;
    VkExtent3D extent = { WIDTH, HEIGHT, 1 };
    struct target color = create_target(physical, dev, format, extent);
    const unsigned image_bytes = WIDTH * HEIGHT * PIXEL_BYTES;
    struct buffer readback = create_buffer(physical, dev, OP_COUNT * image_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkPipeline pipelines[OP_COUNT];
    const unsigned pipeline_count = tile ? 1 : OP_COUNT;
    for (unsigned i = 0; i < pipeline_count; ++i)
        pipelines[i] = create_pipeline(dev, layout, vertex, fragment, format, tile, i);
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkRenderingAttachmentInfo attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = color.view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    for (unsigned i = 0; i < PIXEL_BYTES; ++i) {
        if (integer)
            attachment.clearValue.color.uint32[i] = initial[i];
        else
            attachment.clearValue.color.float32[i] = initial[i] / 255.0f;
    }
    const VkRenderingInfo render = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {WIDTH, HEIGHT}},
        .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &attachment };
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkResetCommandBuffer(cmd, 0), "reset");
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    for (unsigned op = 0; op < OP_COUNT; ++op) {
        VkImageMemoryBarrier image = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = op ? VK_ACCESS_TRANSFER_READ_BIT : 0,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = op ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = color.image, .subresourceRange = range };
        vkCmdPipelineBarrier(cmd, op ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &image);
        vkCmdBeginRendering(cmd, &render);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[tile ? 0 : op]);
        if (tile)
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(truth[op]), &truth[op]);
        vkCmdDraw(cmd, 6, 1, 0, 0);
        vkCmdEndRendering(cmd);
        image.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        image.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, NULL, 0, NULL, 1, &image);
        const VkBufferImageCopy copy = {
            .bufferOffset = op * image_bytes,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = extent };
        vkCmdCopyImageToBuffer(cmd, color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.handle, 1, &copy);
    }
    const VkMemoryBarrier visibility = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &visibility, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");

    unsigned differences = 0;
    for (unsigned op = 0; op < OP_COUNT; ++op) {
        uint8_t expected[PIXEL_BYTES];
        for (unsigned ch = 0; ch < PIXEL_BYTES; ++ch)
            expected[ch] = ch == 1 ? initial[ch] :
                apply_logic(truth[op], second[ch], apply_logic(truth[op], first[ch], initial[ch]));
        const uint8_t *pixels = (const uint8_t *)readback.data + op * image_bytes;
        unsigned wrong = 0;
        for (unsigned pixel = 0; pixel < WIDTH * HEIGHT; ++pixel)
            wrong += memcmp(pixels + pixel * PIXEL_BYTES, expected, PIXEL_BYTES) != 0;
        if (wrong)
            printf("WINETONG_VK_TILE_LOGIC_MISMATCH format=%d op=%u pixels=%u\n", format, op, wrong);
        differences += wrong;
    }
    for (unsigned i = 0; i < pipeline_count; ++i)
        vkDestroyPipeline(dev, pipelines[i], NULL);
    vkUnmapMemory(dev, readback.memory);
    vkDestroyBuffer(dev, readback.handle, NULL);
    vkFreeMemory(dev, readback.memory, NULL);
    vkDestroyImageView(dev, color.view, NULL);
    vkDestroyImage(dev, color.image, NULL);
    vkFreeMemory(dev, color.memory, NULL);
    return differences;
}

int main(int argc, char **argv)
{
    require(argc == 5 && (!strcmp(argv[1], "tile") || !strcmp(argv[1], "native") || !strcmp(argv[1], "driver")),
            "usage-mode-vertex-uint-unorm");
    const bool tile = !strcmp(argv[1], "tile");
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo inst_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&inst_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkResult enumeration = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require((enumeration == VK_SUCCESS || enumeration == VK_INCOMPLETE) && count, "physical");
    VkPhysicalDeviceShaderTileImagePropertiesEXT tile_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_PROPERTIES_EXT };
    VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = tile ? &tile_props : NULL };
    vkGetPhysicalDeviceProperties2(physical, &props);
    VkPhysicalDeviceShaderTileImageFeaturesEXT tile_feats = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TILE_IMAGE_FEATURES_EXT };
    VkPhysicalDeviceVulkan13Features v13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = tile ? &tile_feats : NULL };
    VkPhysicalDeviceFeatures2 feats = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v13 };
    vkGetPhysicalDeviceFeatures2(physical, &feats);
    printf("WINETONG_VK_TILE_LOGIC_CAP mode=%s gpu=%s logic=%u tile=%u accelerated=%u\n", argv[1],
           props.properties.deviceName, feats.features.logicOp, tile_feats.shaderTileImageColorReadAccess,
           tile_props.shaderTileImageCoherentReadAccelerated);
    require(v13.dynamicRendering && (tile ? tile_feats.shaderTileImageColorReadAccess : feats.features.logicOp),
            "features");
    v13 = (VkPhysicalDeviceVulkan13Features) { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = tile ? &tile_feats : NULL, .dynamicRendering = VK_TRUE };
    tile_feats.shaderTileImageDepthReadAccess = VK_FALSE;
    tile_feats.shaderTileImageStencilReadAccess = VK_FALSE;
    feats.features = (VkPhysicalDeviceFeatures) { .logicOp = !tile };
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t index = 0;
    while (index < count && !(families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++index;
    free(families);
    require(index < count, "graphics-queue");
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = index, .queueCount = 1, .pQueuePriorities = &priority };
    const char *extensions[] = { VK_EXT_SHADER_TILE_IMAGE_EXTENSION_NAME };
    const VkDeviceCreateInfo dev_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &feats,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = tile ? 1 : 0, .ppEnabledExtensionNames = tile ? extensions : NULL };
    VkDevice dev;
    check(vkCreateDevice(physical, &dev_info, NULL, &dev), "device");
    VkQueue queue;
    vkGetDeviceQueue(dev, index, 0, &queue);
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = index, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandPool pool;
    check(vkCreateCommandPool(dev, &pool_info, NULL, &pool), "pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(dev, &cmd_info, &cmd), "commands");
    const VkPushConstantRange push = { .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(dev, &layout_info, NULL, &layout), "layout");
    VkShaderModule vertex = load_shader(dev, argv[2]);
    VkShaderModule uint_frag = load_shader(dev, argv[3]);
    VkShaderModule unorm_frag = load_shader(dev, argv[4]);
    unsigned uint_wrong = check_format(physical, dev, queue, cmd, layout, vertex, uint_frag, VK_FORMAT_R8G8B8A8_UINT, tile);
    unsigned unorm_wrong = check_format(physical, dev, queue, cmd, layout, vertex, unorm_frag, VK_FORMAT_R8G8B8A8_UNORM, tile);
    printf("WINETONG_VK_TILE_LOGIC_RESULT mode=%s tests=%u uint_wrong=%u unorm_wrong=%u\n",
           argv[1], 2 * OP_COUNT, uint_wrong, unorm_wrong);
    vkDestroyShaderModule(dev, unorm_frag, NULL);
    vkDestroyShaderModule(dev, uint_frag, NULL);
    vkDestroyShaderModule(dev, vertex, NULL);
    vkDestroyPipelineLayout(dev, layout, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
    return uint_wrong || unorm_wrong;
}
