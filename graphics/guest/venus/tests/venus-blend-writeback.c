/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_VK_BLEND_WRITEBACK_ERROR"
#include "vulkan-render-test.h"

enum { WIDTH = 4, HEIGHT = 2, CHANNELS = 4 };
static const VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT;
static const VkExtent3D extent = { WIDTH, HEIGHT, 1 };
static const VkColorComponentFlags rgba = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

struct image {
    struct target target;
    VkImageLayout layout;
};

static VkPipeline make_pipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule vertex,
                                VkShaderModule fragment, uint32_t count,
                                VkPipelineColorBlendAttachmentState attachment, VkRect2D scissor)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fragment, .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo input = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkViewport viewport = { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 };
    const VkPipelineViewportStateCreateInfo view = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState attachments[CHANNELS];
    VkFormat formats[CHANNELS];
    for (uint32_t i = 0; i < count; ++i) {
        attachments[i] = attachment;
        formats[i] = format;
    }
    const VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = count, .pAttachments = attachments };
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = count, .pColorAttachmentFormats = formats };
    const VkGraphicsPipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering, .stageCount = 2, .pStages = stages, .pVertexInputState = &input,
        .pInputAssemblyState = &assembly, .pViewportState = &view, .pRasterizationState = &raster,
        .pMultisampleState = &samples, .pColorBlendState = &blend, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &pipeline), "graphics-pipeline");
    return pipeline;
}

struct access {
    VkPipelineStageFlags stages;
    VkAccessFlags flags;
};

static struct access image_access(VkImageLayout layout)
{
    switch (layout) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return (struct access){ VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT };
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        return (struct access){ VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT };
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
        return (struct access){ VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT };
    default:
        return (struct access){ VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0 };
    }
}

static void transition(VkCommandBuffer cmd, struct image *image, VkImageLayout layout)
{
    const struct access src = image_access(image->layout), dst = image_access(layout);
    const VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src.flags, .dstAccessMask = dst.flags, .oldLayout = image->layout, .newLayout = layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image->target.image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cmd, src.stages, dst.stages, 0, 0, NULL, 0, NULL, 1, &barrier);
    image->layout = layout;
}

static void render(VkCommandBuffer cmd, struct image *images, uint32_t count, VkAttachmentLoadOp load,
                   VkPipelineLayout layout, VkPipeline pipeline, VkDescriptorSet set, uint32_t vertices)
{
    VkRenderingAttachmentInfo attachments[CHANNELS];
    for (uint32_t i = 0; i < count; ++i) {
        transition(cmd, &images[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        attachments[i] = (VkRenderingAttachmentInfo) { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = images[i].target.view, .imageLayout = images[i].layout,
            .loadOp = load, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.color.float32 = { 0.25, 0.5, 0.125, 0.75 } };
    }
    const VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea.extent = { WIDTH, HEIGHT }, .layerCount = 1, .colorAttachmentCount = count,
        .pColorAttachments = attachments };
    vkCmdBeginRendering(cmd, &info);
    if (pipeline) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        if (set)
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
        vkCmdDraw(cmd, vertices, 1, 0, 0);
    }
    vkCmdEndRendering(cmd);
}

static void snapshot(VkCommandBuffer cmd, struct image *image, struct buffer readback)
{
    transition(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageExtent = extent };
    vkCmdCopyImageToBuffer(cmd, image->target.image, image->layout, readback.handle, 1, &copy);
}

static void set_images(VkDevice device, VkDescriptorSet set, VkSampler sampler,
                       const struct image *images, uint32_t count)
{
    VkDescriptorImageInfo descriptors[CHANNELS];
    for (uint32_t i = 0; i < CHANNELS; ++i)
        descriptors[i] = (VkDescriptorImageInfo){ .sampler = sampler, .imageView = images[i % count].target.view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
        .descriptorCount = CHANNELS, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = descriptors };
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
}

static VkShaderModule shader(VkDevice device, const char *dir, const char *name)
{
    char path[4096];
    const int length = snprintf(path, sizeof(path), "%s/%s", dir, name);
    require(length > 0 && (size_t)length < sizeof(path), "shader-path");
    return load_shader(device, path);
}

static uint32_t compare(const struct buffer *readback, uint32_t snapshots)
{
    /* Exact half-float encodings after the first dual-source draw, the
     * destination-alpha draw, and the second dual-source draw. */
    static const uint16_t expected[][2][CHANNELS] = {
        { { 0x3400, 0x3800, 0x3000, 0x3a00 }, { 0x2f00, 0x3480, 0x2d00, 0x3820 } },
        { { 0x3580, 0x3800, 0x3000, 0x3400 }, { 0x3190, 0x3480, 0x2d00, 0x3400 } },
        { { 0x3580, 0x3800, 0x3000, 0x3400 }, { 0x2e64, 0x3260, 0x2c70, 0x3740 } },
    };
    uint32_t mismatches = 0;
    for (uint32_t frame = 0; frame < snapshots; ++frame) {
        const uint32_t reference = frame == 3 ? 2 : frame;
        const uint16_t (*pixels)[CHANNELS] = readback[frame].data;
        for (uint32_t i = 0; i < WIDTH * HEIGHT; ++i) {
            const uint16_t *want = expected[reference][i == 1 || i == 2];
            if (memcmp(pixels[i], want, sizeof(pixels[i])) != 0) {
                if (mismatches++ == 0)
                    printf("WINETONG_VK_BLEND_WRITEBACK_PIXEL stage=%u x=%u y=%u actual=%04x,%04x,%04x,%04x expected=%04x,%04x,%04x,%04x\n",
                        frame, i % WIDTH, i / WIDTH, pixels[i][0], pixels[i][1], pixels[i][2], pixels[i][3],
                        want[0], want[1], want[2], want[3]);
            }
        }
    }
    return mismatches;
}

static void destroy_image(VkDevice device, struct image image)
{
    vkDestroyImageView(device, image.target.view, NULL);
    vkDestroyImage(device, image.target.image, NULL);
    vkFreeMemory(device, image.target.memory, NULL);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    require(argc == 3 && (!strcmp(argv[2], "split") || !strcmp(argv[2], "native") ||
                         !strcmp(argv[2], "driver")),
            "usage: venus-blend-writeback SHADER_DIR native|split|driver");
    const int driver = !strcmp(argv[2], "driver");
    const int split = !strcmp(argv[2], "split");
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult devices = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (devices == VK_SUCCESS || devices == VK_INCOMPLETE), "physical-device");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("WINETONG_VK_BLEND_WRITEBACK_DEVICE gpu=%s mode=%s maxTargets=%u\n",
        props.deviceName, argv[2], props.limits.maxColorAttachments);
    require(props.limits.maxColorAttachments >= (split ? CHANNELS : 1), "color-attachment-limit");
    VkFormatProperties fmt;
    vkGetPhysicalDeviceFormatProperties(physical, format, &fmt);
    const VkFormatFeatureFlags supported = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    require((fmt.optimalTilingFeatures & supported) == supported, "blendable-and-sampleable-rgba16f");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    const VkQueueFlags queue_flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    for (; family < count; ++family)
        if (families[family].queueCount && (families[family].queueFlags & queue_flags) == queue_flags)
            break;
    free(families);
    require(family < count, "graphics-queue");
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkPhysicalDeviceVulkan13Features vk13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = VK_TRUE };
    const VkPhysicalDeviceFeatures features = { .dualSrcBlend = !split && !driver };
    const VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &vk13,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    struct image logical = { .target = create_attachment(physical, device, format, extent, usage, VK_IMAGE_ASPECT_COLOR_BIT) };
    struct image observed = { .target = create_target(physical, device, format, extent) };
    struct image channels[CHANNELS];
    if (split)
        for (uint32_t i = 0; i < CHANNELS; ++i)
            channels[i] = (struct image) { .target = create_attachment(physical, device, format, extent,
                usage, VK_IMAGE_ASPECT_COLOR_BIT) };
    const uint32_t snapshots = split ? 3 : 4;
    struct buffer readback[4];
    for (uint32_t i = 0; i < snapshots; ++i)
        readback[i] = create_buffer(physical, device, WIDTH * HEIGHT * CHANNELS * sizeof(uint16_t),
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const uint32_t app_value = 0x4288abcd;
    const struct buffer app_output = create_buffer(physical, device, sizeof(app_value), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    memset(app_output.data, 0, sizeof(app_value));

    const VkDescriptorSetLayoutBinding bindings[] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = CHANNELS, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    const VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = bindings };
    VkDescriptorSetLayout set_layout;
    check(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout), "descriptor-set-layout");
    const VkPushConstantRange constants = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(app_value) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &constants };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "pipeline-layout");
    const VkDescriptorSetLayout layouts[] = { set_layout, set_layout };
    const uint32_t set_count = split ? 2 : 1;
    const VkDescriptorPoolSize sizes[] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, set_count * CHANNELS },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, set_count },
    };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = set_count, .poolSizeCount = 2, .pPoolSizes = sizes };
    VkDescriptorPool descriptor_pool;
    check(vkCreateDescriptorPool(device, &pool_info, NULL, &descriptor_pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptor_pool, .descriptorSetCount = set_count, .pSetLayouts = layouts };
    VkDescriptorSet sets[2];
    check(vkAllocateDescriptorSets(device, &alloc, sets), "descriptors");
    const VkSamplerCreateInfo sampler_info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    VkSampler sampler;
    check(vkCreateSampler(device, &sampler_info, NULL, &sampler), "sampler");
    set_images(device, sets[0], sampler, &logical, 1);
    if (split)
        set_images(device, sets[1], sampler, channels, CHANNELS);
    const VkDescriptorBufferInfo app_buffer = { .buffer = app_output.handle, .range = sizeof(app_value) };
    const VkWriteDescriptorSet app_descriptor = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[0],
        .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &app_buffer };
    vkUpdateDescriptorSets(device, 1, &app_descriptor, 0, NULL);
    VkShaderModule app_shader = shader(device, argv[1], "blend-client.spv");
    const VkComputePipelineCreateInfo app_info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = app_shader, .pName = "main" }, .layout = layout };
    VkPipeline app_pipeline;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &app_info, NULL, &app_pipeline), "application-compute");
    vkDestroyShaderModule(device, app_shader, NULL);

    const VkRect2D full = { .extent = { WIDTH, HEIGHT } };
    const VkRect2D partial = { .offset = { 1, 0 }, .extent = { 2, 1 } };
    VkPipelineColorBlendAttachmentState dual = { .blendEnable = VK_TRUE, .colorWriteMask = rgba,
        .srcColorBlendFactor = VK_BLEND_FACTOR_SRC1_ALPHA, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA, .dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC1_ALPHA };
    if (split)
        dual = (VkPipelineColorBlendAttachmentState){ .blendEnable = VK_TRUE, .colorWriteMask = VK_COLOR_COMPONENT_R_BIT,
            .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA };
    const VkPipelineColorBlendAttachmentState follow = { .blendEnable = VK_TRUE, .colorWriteMask = rgba & ~VK_COLOR_COMPONENT_G_BIT,
        .srcColorBlendFactor = VK_BLEND_FACTOR_DST_ALPHA, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO };
    const VkPipelineColorBlendAttachmentState overwrite = { .colorWriteMask = rgba };
    VkShaderModule mesh = shader(device, argv[1], "venus-blend-attachments.vert.spv");
    VkShaderModule full_screen = shader(device, argv[1], "venus-blend-fullscreen.vert.spv");
    VkShaderModule dual_shader = shader(device, argv[1],
        split ? "blend-writeback-split.spv" : "blend-writeback-native.spv");
    VkShaderModule follow_shader = shader(device, argv[1], "blend-follow.spv");
    VkShaderModule observe_shader = shader(device, argv[1], "blend-observe.spv");
    VkPipeline dual_pipeline = make_pipeline(device, layout, mesh, dual_shader, split ? CHANNELS : 1, dual, partial);
    VkPipeline follow_pipeline = make_pipeline(device, layout, full_screen, follow_shader, 1, follow, full);
    VkPipeline observe_pipeline = make_pipeline(device, layout, full_screen, observe_shader, 1, overwrite, full);
    VkPipeline seed_pipeline = VK_NULL_HANDLE, merge_pipeline = VK_NULL_HANDLE;
    if (split) {
        VkShaderModule seed = shader(device, argv[1], "blend-seed.spv");
        VkShaderModule merge = shader(device, argv[1], "blend-merge.spv");
        seed_pipeline = make_pipeline(device, layout, full_screen, seed, CHANNELS, overwrite, full);
        merge_pipeline = make_pipeline(device, layout, full_screen, merge, 1, overwrite, full);
        vkDestroyShaderModule(device, seed, NULL);
        vkDestroyShaderModule(device, merge, NULL);
    }
    vkDestroyShaderModule(device, observe_shader, NULL);
    vkDestroyShaderModule(device, follow_shader, NULL);
    vkDestroyShaderModule(device, dual_shader, NULL);
    vkDestroyShaderModule(device, full_screen, NULL);
    vkDestroyShaderModule(device, mesh, NULL);

    const VkCommandPoolCreateInfo commands = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &commands, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, app_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, sets, 0, NULL);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(app_value), &app_value);
    render(cmd, &logical, 1, VK_ATTACHMENT_LOAD_OP_CLEAR, layout, VK_NULL_HANDLE, VK_NULL_HANDLE, 0);
    for (uint32_t cycle = 0; cycle < 2; ++cycle) {
        if (split) {
            transition(cmd, &logical, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            render(cmd, channels, CHANNELS, VK_ATTACHMENT_LOAD_OP_DONT_CARE, layout, seed_pipeline, sets[0], 3);
            render(cmd, channels, CHANNELS, VK_ATTACHMENT_LOAD_OP_LOAD, layout, dual_pipeline, VK_NULL_HANDLE, 6);
            for (uint32_t i = 0; i < CHANNELS; ++i)
                transition(cmd, &channels[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            render(cmd, &logical, 1, VK_ATTACHMENT_LOAD_OP_DONT_CARE, layout, merge_pipeline, sets[1], 3);
        } else {
            render(cmd, &logical, 1, VK_ATTACHMENT_LOAD_OP_LOAD, layout, dual_pipeline, VK_NULL_HANDLE, 6);
        }
        if (cycle == 0) {
            snapshot(cmd, &logical, readback[0]);
            render(cmd, &logical, 1, VK_ATTACHMENT_LOAD_OP_LOAD, layout, follow_pipeline, VK_NULL_HANDLE, 3);
            snapshot(cmd, &logical, readback[1]);
        }
    }
    transition(cmd, &logical, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    render(cmd, &observed, 1, VK_ATTACHMENT_LOAD_OP_DONT_CARE, layout, observe_pipeline, sets[0], 3);
    snapshot(cmd, &observed, readback[2]);
    if (!split) {
        transition(cmd, &logical, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        const VkRenderingAttachmentInfo target = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = logical.target.view, .imageLayout = logical.layout,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.color.float32 = { 0.25, 0.5, 0.125, 0.75 } };
        const VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = { WIDTH, HEIGHT },
            .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &target };
        vkCmdBeginRendering(cmd, &info);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dual_pipeline);
        vkCmdDraw(cmd, 6, 1, 0, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, follow_pipeline);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dual_pipeline);
        vkCmdDraw(cmd, 6, 1, 0, 0);
        vkCmdEndRendering(cmd);
        snapshot(cmd, &logical, readback[3]);
    }
    vkCmdDispatch(cmd, 1, 1, 1);
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "fence");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, fence), "submit");
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)), "wait");
    const uint32_t mismatches = compare(readback, snapshots);
    const uint32_t marker = *(const uint32_t *)app_output.data;
    printf("WINETONG_VK_BLEND_WRITEBACK_RESULT mode=%s mismatches=%u pixels=%u snapshots=%u appCompute=%08x\n",
        argv[2], mismatches, WIDTH * HEIGHT, snapshots, marker);

    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    for (uint32_t i = 0; i < snapshots; ++i) {
        vkUnmapMemory(device, readback[i].memory);
        vkDestroyBuffer(device, readback[i].handle, NULL);
        vkFreeMemory(device, readback[i].memory, NULL);
    }
    vkUnmapMemory(device, app_output.memory);
    vkDestroyBuffer(device, app_output.handle, NULL);
    vkFreeMemory(device, app_output.memory, NULL);
    vkDestroyPipeline(device, app_pipeline, NULL);
    vkDestroyPipeline(device, seed_pipeline, NULL);
    vkDestroyPipeline(device, merge_pipeline, NULL);
    vkDestroyPipeline(device, observe_pipeline, NULL);
    vkDestroyPipeline(device, follow_pipeline, NULL);
    vkDestroyPipeline(device, dual_pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorPool(device, descriptor_pool, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkDestroySampler(device, sampler, NULL);
    if (split)
        for (uint32_t i = 0; i < CHANNELS; ++i)
            destroy_image(device, channels[i]);
    destroy_image(device, observed);
    destroy_image(device, logical);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return mismatches != 0 || marker != app_value;
}
