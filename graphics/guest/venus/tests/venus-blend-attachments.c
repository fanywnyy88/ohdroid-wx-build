/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_VK_BLEND_ERROR"
#include "vulkan-render-test.h"

enum { MaxAttachments = 3, Components = 4 };

static const VkFormat color_format = VK_FORMAT_R16G16B16A16_SFLOAT;

static VkPipeline create_pipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule vs,
                                  VkShaderModule fs, uint32_t target_count)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fs, .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
    const VkViewport viewport = { .width = 1, .height = 1, .maxDepth = 1 };
    const VkRect2D scissor = { .extent = { 1, 1 } };
    const VkPipelineViewportStateCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState attachments[MaxAttachments];
    VkFormat formats[MaxAttachments];
    const int split = target_count > 1;
    for (uint32_t i = 0; i < target_count; ++i) {
        attachments[i] = (VkPipelineColorBlendAttachmentState) {
            .blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstColorBlendFactor = split ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC1_COLOR,
            .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_ADD,
            .colorWriteMask = split ? 1u << i : 7,
        };
        formats[i] = color_format;
    }
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = target_count, .pAttachments = attachments };
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = target_count, .pColorAttachmentFormats = formats };
    const VkGraphicsPipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering, .stageCount = 2, .pStages = stages, .pVertexInputState = &input,
        .pInputAssemblyState = &assembly, .pRasterizationState = &raster, .pViewportState = &view,
        .pMultisampleState = &samples, .pColorBlendState = &blend, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &pipeline), "graphics-pipeline");
    return pipeline;
}

int main(int argc, char **argv)
{
    if (argc != 4 || (strcmp(argv[3], "native") != 0 && strcmp(argv[3], "split") != 0)) {
        fprintf(stderr, "usage: %s VERTEX_SPV FRAGMENT_SPV native|split\n", argv[0]);
        return 2;
    }
    const int split = strcmp(argv[3], "split") == 0;
    const uint32_t num_targets = split ? MaxAttachments : 1;
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong ordered blend", .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult devices = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (devices == VK_SUCCESS || devices == VK_INCOMPLETE), "physical-device");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("WINETONG_VK_BLEND_DEVICE gpu=%s mode=%s maxTargets=%u\n",
           props.deviceName, argv[3], props.limits.maxColorAttachments);
    fflush(stdout);
    require(props.limits.maxColorAttachments >= num_targets, "color-attachment-limit");
    VkFormatProperties format;
    vkGetPhysicalDeviceFormatProperties(physical, color_format, &format);
    require(format.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT, "blendable-rgba16f");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    for (; family < count; ++family)
        if (families[family].queueCount && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            break;
    free(families);
    require(family < count, "graphics-queue");
    const VkPhysicalDeviceVulkan13Features vk13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = VK_TRUE };
    const VkPhysicalDeviceFeatures features = { .independentBlend = split, .dualSrcBlend = !split };
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &vk13,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features };
    VkDevice device;
    check(vkCreateDevice(physical, &create, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    struct target targets[MaxAttachments];
    VkRenderingAttachmentInfo attachments[MaxAttachments];
    VkImageMemoryBarrier barriers[MaxAttachments];
    for (uint32_t i = 0; i < num_targets; ++i) {
        targets[i] = create_target(physical, device, color_format, (VkExtent3D) { 1, 1, 1 });
        attachments[i] = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = targets[i].view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.color.float32 = { 0.25f, 0.5f, 0.125f, 0.75f } };
        barriers[i] = (VkImageMemoryBarrier) { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .image = targets[i].image, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    }
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "pipeline-layout");
    VkShaderModule vs = load_shader(device, argv[1]), fs = load_shader(device, argv[2]);
    VkPipeline pipeline = create_pipeline(device, layout, vs, fs, num_targets);
    vkDestroyShaderModule(device, fs, NULL);
    vkDestroyShaderModule(device, vs, NULL);
    const struct buffer readback = create_buffer(physical, device,
        MaxAttachments * Components * sizeof(uint16_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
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
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 0, NULL, 0, NULL, num_targets, barriers);
    const VkRenderingInfo render = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = { 1, 1 },
        .layerCount = 1, .colorAttachmentCount = num_targets, .pColorAttachments = attachments };
    vkCmdBeginRendering(cmd, &render);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdDraw(cmd, 6, 1, 0, 0);
    vkCmdEndRendering(cmd);
    for (uint32_t i = 0; i < num_targets; ++i) {
        barriers[i].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        barriers[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barriers[i].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        barriers[i].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, num_targets, barriers);
    for (uint32_t i = 0; i < num_targets; ++i) {
        const VkBufferImageCopy copy = { .bufferOffset = i * Components * sizeof(uint16_t),
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { 1, 1, 1 } };
        vkCmdCopyImageToBuffer(cmd, targets[i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.handle, 1, &copy);
    }
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "fence");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, fence), "submit");
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)), "wait");

    const uint16_t expected[Components] = { 0x3700, 0x3500, 0x3140, 0x3a00 };
    const uint16_t initial[Components] = { 0x3400, 0x3800, 0x3000, 0x3a00 };
    const uint16_t *data = readback.data;
    int match = 1;
    for (uint32_t i = 0; i < num_targets; ++i) {
        const uint16_t *pixel = &data[i * Components];
        for (uint32_t channel = 0; channel < Components; ++channel)
            match &= pixel[channel] == (split && i != channel ? initial[channel] : expected[channel]);
        printf("WINETONG_VK_BLEND_TARGET index=%u raw=%04x,%04x,%04x,%04x\n", i, pixel[0], pixel[1], pixel[2], pixel[3]);
    }
    printf("WINETONG_VK_BLEND_RESULT mode=%s status=%d\n", argv[3], !match);

    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    vkUnmapMemory(device, readback.memory);
    vkDestroyBuffer(device, readback.handle, NULL);
    vkFreeMemory(device, readback.memory, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    for (uint32_t i = 0; i < num_targets; ++i) {
        vkDestroyImageView(device, targets[i].view, NULL);
        vkDestroyImage(device, targets[i].image, NULL);
        vkFreeMemory(device, targets[i].memory, NULL);
    }
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return !match;
}
