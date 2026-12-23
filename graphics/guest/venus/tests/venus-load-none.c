/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_LOAD_NONE"
#include "vulkan-render-test.h"

#include <stdbool.h>

enum { WIDTH = 32, HEIGHT = 32, PIXEL_BYTES = 4, IMAGE_BYTES = WIDTH * HEIGHT * PIXEL_BYTES };
static const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
static const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

struct depth_target {
    struct target image;
    VkFormat format;
    VkImageAspectFlags aspects;
};

enum mode { NATIVE, ELIDE, RETAIN_FORMAT, DRIVER_INLINE, DRIVER_SECONDARY };

static bool test_driver(enum mode mode)
{
    return mode == DRIVER_INLINE || mode == DRIVER_SECONDARY;
}

static VkPipeline make_pipeline(VkDevice device, VkPipelineLayout layout,
                                VkShaderModule vertex, VkShaderModule fragment, enum mode mode, const struct depth_target *depth)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fragment, .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1,
    };
    const VkViewport view = { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 };
    const VkRect2D scissor = { .extent = { WIDTH, HEIGHT } };
    const VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .pViewports = &view, .scissorCount = 1, .pScissors = &scissor,
    };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkPipelineColorBlendAttachmentState blend_attachments[] = {
        { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT },
        { .colorWriteMask = 0 },
    };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 2, .pAttachments = blend_attachments,
    };
    const VkPipelineDepthStencilStateCreateInfo depth_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
    };
    const VkFormat depth_format = mode == ELIDE ? VK_FORMAT_UNDEFINED : depth->format;
    const VkFormat formats[] = { format, mode == ELIDE ? VK_FORMAT_UNDEFINED : format };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 2, .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = depth_format,
        .stencilAttachmentFormat = depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? depth_format : VK_FORMAT_UNDEFINED,
    };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &input, .pInputAssemblyState = &assembly,
        .pRasterizationState = &raster, .pViewportState = &viewport, .pMultisampleState = &samples,
        .pDepthStencilState = &depth_state, .pColorBlendState = &blend, .layout = layout,
    };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "pipeline");
    return pipeline;
}

static void transition_image(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspects,
                             VkImageLayout old_layout, VkImageLayout new_layout,
                       VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                       VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
    const VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .image = image, .subresourceRange = { aspects, 0, 1, 0, 1 },
        .oldLayout = old_layout, .newLayout = new_layout, .srcAccessMask = src_access, .dstAccessMask = dst_access,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
    };
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
}

static void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout old_layout, VkImageLayout new_layout,
                       VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                       VkPipelineStageFlags dst_stage, VkAccessFlags dst_access)
{
    transition_image(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, old_layout, new_layout,
                     src_stage, src_access, dst_stage, dst_access);
}

static VkFormat choose_depth_format(VkPhysicalDevice physical, bool stencil)
{
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkFormat formats[] = { VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT };
    for (unsigned i = stencil ? 0 : 2; i < (stencil ? 2u : 3u); i++) {
        VkImageFormatProperties properties;
        if (vkGetPhysicalDeviceImageFormatProperties(physical, formats[i], VK_IMAGE_TYPE_2D,
                                                    VK_IMAGE_TILING_OPTIMAL, usage, 0, &properties) == VK_SUCCESS)
            return formats[i];
    }
    return VK_FORMAT_UNDEFINED;
}

static void seed_depth(VkCommandBuffer cmd, const struct depth_target *depth, bool bound)
{
    const VkImage image = depth->image.image;
    transition_image(cmd, image, depth->aspects, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    const VkClearDepthStencilValue clear = { 1.0f, 37 };
    const VkImageSubresourceRange aspects = { depth->aspects, 0, 1, 0, 1 };
    vkCmdClearDepthStencilImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &aspects);
    if (bound)
        transition_image(cmd, image, depth->aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
}

static void copy_depth(VkCommandBuffer cmd, const struct depth_target *depth, bool bound, VkBuffer readback)
{
    const VkImage image = depth->image.image;
    transition_image(cmd, image, depth->aspects,
                     bound ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    const VkBufferImageCopy regions[] = {
        { .bufferOffset = 2 * IMAGE_BYTES,
          .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .layerCount = 1 },
          .imageExtent = { WIDTH, HEIGHT, 1 } },
        { .bufferOffset = 3 * IMAGE_BYTES,
          .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT, .layerCount = 1 },
          .imageExtent = { WIDTH, HEIGHT, 1 } },
    };
    const uint32_t count = depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? 2 : 1;
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, count, regions);
}

static size_t check_depth(const struct depth_target *depth, const uint8_t *data)
{
    if (!depth->aspects)
        return 0;
    const bool stencil = depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT;
    const bool packed = depth->format == VK_FORMAT_D24_UNORM_S8_UINT;
    const uint32_t mask = packed ? 0xffffff : UINT32_MAX;
    const uint32_t expected = packed ? 0xffffff : 0x3f800000;
    for (unsigned pixel = 0; pixel < WIDTH * HEIGHT; pixel++) {
        uint32_t word;
        memcpy(&word, data + 2 * IMAGE_BYTES + pixel * sizeof(word), sizeof(word));
        require((word & mask) == expected, "depth-pixel");
        if (stencil)
            require(data[3 * IMAGE_BYTES + pixel] == 37, "stencil-pixel");
    }
    return WIDTH * HEIGHT * ((packed ? 3 : 4) + stencil);
}

static void draw(VkCommandBuffer cmd, VkPipeline pipeline)
{
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

static void record_secondary(VkCommandBuffer cmd, VkPipeline pipeline, const struct depth_target *depth)
{
    const VkFormat formats[] = { format, format };
    const VkCommandBufferInheritanceRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
        .colorAttachmentCount = 2, .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = depth->format,
        .stencilAttachmentFormat = depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? depth->format : VK_FORMAT_UNDEFINED,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkCommandBufferInheritanceInfo inherited = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &rendering,
    };
    const VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .pInheritanceInfo = &inherited,
        .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT | VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
    };
    check(vkBeginCommandBuffer(cmd, &begin), "begin-secondary");
    draw(cmd, pipeline);
    check(vkEndCommandBuffer(cmd), "end-secondary");
}

static void record(VkCommandBuffer cmd, VkCommandBuffer secondary, VkPipeline pipeline, const struct target targets[2],
                   const struct depth_target *depth, VkBuffer readback, enum mode mode)
{
    const bool bound = mode == NATIVE || test_driver(mode);
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    if (depth->aspects)
        seed_depth(cmd, depth, bound);
    transition(cmd, targets[1].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    const VkClearColorValue seed = { .float32 = { 0, 1, 0, 1 } };
    vkCmdClearColorImage(cmd, targets[1].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &seed, 1, &range);
    if (bound)
        transition(cmd, targets[1].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
    transition(cmd, targets[0].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    const VkRenderingAttachmentInfo attachments[] = {
        { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = targets[0].view,
          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE },
        { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
          .imageView = bound ? targets[1].view : VK_NULL_HANDLE,
          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .loadOp = bound ? VK_ATTACHMENT_LOAD_OP_NONE_EXT : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
          .storeOp = VK_ATTACHMENT_STORE_OP_NONE_KHR },
    };
    const VkRenderingAttachmentInfo depth_info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = depth->image.view, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_NONE_EXT, .storeOp = VK_ATTACHMENT_STORE_OP_NONE_KHR,
    };
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { .extent = { WIDTH, HEIGHT } },
        .pDepthAttachment = bound && depth->aspects ? &depth_info : NULL,
        .pStencilAttachment = bound && (depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) ? &depth_info : NULL,
        .flags = secondary ? VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT : 0,
        .layerCount = 1, .colorAttachmentCount = 2, .pColorAttachments = attachments,
    };
    const unsigned passes = secondary ? 2 : 1;
    for (unsigned pass = 0; pass < passes; pass++) {
        if (pass)
            transition(cmd, targets[0].image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        vkCmdBeginRendering(cmd, &rendering);
        if (secondary)
            vkCmdExecuteCommands(cmd, 1, &secondary);
        else
            draw(cmd, pipeline);
        vkCmdEndRendering(cmd);
    }

    transition(cmd, targets[0].image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    transition(cmd, targets[1].image,
               bound ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    for (unsigned i = 0; i < 2; i++) {
        const VkBufferImageCopy copy = {
            .bufferOffset = i * IMAGE_BYTES,
            .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1 },
            .imageExtent = { WIDTH, HEIGHT, 1 },
        };
        vkCmdCopyImageToBuffer(cmd, targets[i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    }
    if (depth->aspects)
        copy_depth(cmd, depth, bound, readback);
    const VkMemoryBarrier host = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
}

int main(int argc, char **argv)
{
    require(argc == 4 || argc == 5,
            "usage: venus-load-none MODE VERTEX.spv FRAGMENT.spv [color|depth|depth-stencil]");
    const char *profile = argc == 5 ? argv[4] : "color";
    const bool stencil = !strcmp(profile, "depth-stencil");
    const bool use_depth = stencil || !strcmp(profile, "depth");
    require(use_depth || !strcmp(profile, "color"), "profile");
    enum mode mode = ELIDE;
    if (!strcmp(argv[1], "native"))
        mode = NATIVE;
    else if (!strcmp(argv[1], "retain-format"))
        mode = RETAIN_FORMAT;
    else if (!strcmp(argv[1], "driver-inline"))
        mode = DRIVER_INLINE;
    else if (!strcmp(argv[1], "driver-secondary"))
        mode = DRIVER_SECONDARY;
    else
        require(!strcmp(argv[1], "elide"), "mode");
    const VkApplicationInfo application = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application,
    };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, NULL), "devices");
    require(count == 1, "select-one-icd");
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical");

    check(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL), "extension-count");
    VkExtensionProperties *extensions = calloc(count, sizeof(*extensions));
    require(extensions != NULL, "extensions-memory");
    check(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions), "extensions");
    const char *load_extension = NULL;
    bool unused_extension = false;
    for (uint32_t i = 0; i < count; i++) {
        const char *name = extensions[i].extensionName;
        if (!strcmp(name, "VK_KHR_load_store_op_none"))
            load_extension = "VK_KHR_load_store_op_none";
        if (!load_extension && !strcmp(name, VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME))
            load_extension = VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME;
        if (!strcmp(name, VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME))
            unused_extension = true;
    }
    free(extensions);
    VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT unused = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT,
    };
    VkPhysicalDeviceFeatures2 supported = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = unused_extension ? &unused : NULL,
    };
    vkGetPhysicalDeviceFeatures2(physical, &supported);
    require(supported.features.independentBlend, "independent-blend");
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf(VULKAN_TEST_TAG " CAP device=%s native=%s unused_attachment_formats=%u\n", properties.deviceName,
           load_extension ? load_extension : "absent", unused.dynamicRenderingUnusedAttachments);
    if ((mode == NATIVE && !load_extension) ||
        (mode == RETAIN_FORMAT && !unused.dynamicRenderingUnusedAttachments)) {
        printf(VULKAN_TEST_TAG " SKIP mode=%s\n", argv[1]);
        vkDestroyInstance(instance, NULL);
        return 77;
    }
    const char *extension = mode == NATIVE ? load_extension : VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME;

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-families-memory");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        family++;
    free(families);
    require(family < count, "graphics-queue");

    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority,
    };
    const VkPhysicalDeviceDynamicRenderingFeatures dynamic = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, .dynamicRendering = VK_TRUE,
        .pNext = mode == RETAIN_FORMAT ? &unused : NULL,
    };
    const VkPhysicalDeviceFeatures enabled = { .independentBlend = VK_TRUE };
    const VkDeviceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dynamic,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &enabled,
        .enabledExtensionCount = mode == NATIVE || mode == RETAIN_FORMAT, .ppEnabledExtensionNames = &extension,
    };
    VkDevice device;
    check(vkCreateDevice(physical, &info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "layout");
    VkShaderModule vertex = load_shader(device, argv[2]);
    VkShaderModule fragment = load_shader(device, argv[3]);
    const VkExtent3D extent = { WIDTH, HEIGHT, 1 };
    struct depth_target depth = { 0 };
    if (use_depth) {
        depth.format = choose_depth_format(physical, stencil);
        require(depth.format != VK_FORMAT_UNDEFINED, "depth-format");
        depth.aspects = VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        depth.image = create_attachment(physical, device, depth.format, extent,
                                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                        depth.aspects);
    }
    VkPipeline pipeline = make_pipeline(device, layout, vertex, fragment, mode, &depth);
    vkDestroyShaderModule(device, vertex, NULL);
    vkDestroyShaderModule(device, fragment, NULL);

    const struct target targets[] = {
        create_target(physical, device, format, extent),
        create_attachment(physical, device, format, extent,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT),
    };
    const size_t buffer_size = (2 + use_depth) * IMAGE_BYTES + (stencil ? WIDTH * HEIGHT : 0);
    struct buffer readback = create_buffer(physical, device, buffer_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkCommandPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
    };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "pool");
    VkCommandBufferAllocateInfo allocate = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &allocate, &cmd), "command");
    VkCommandBuffer secondary = VK_NULL_HANDLE;
    if (mode == DRIVER_SECONDARY) {
        allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
        check(vkAllocateCommandBuffers(device, &allocate, &secondary), "secondary");
        record_secondary(secondary, pipeline, &depth);
    }
    record(cmd, secondary, pipeline, targets, &depth, readback.handle, mode);
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");

    const uint8_t colors[][PIXEL_BYTES] = { {255, 0, 255, 255}, {0, 255, 0, 255} };
    const uint8_t *data = readback.data;
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned pixel = 0; pixel < WIDTH * HEIGHT; pixel++) {
            const uint8_t *rgba = data + i * IMAGE_BYTES + pixel * PIXEL_BYTES;
            if (memcmp(rgba, colors[i], PIXEL_BYTES) != 0) {
                fprintf(stderr, VULKAN_TEST_TAG " mode=%s attachment=%u pixel=%u rgba=%u,%u,%u,%u\n",
                        argv[1], i, pixel, rgba[0], rgba[1], rgba[2], rgba[3]);
                return 1;
            }
        }
    }
    const size_t checked = 2 * IMAGE_BYTES + check_depth(&depth, data);
    printf(VULKAN_TEST_TAG " PASS mode=%s device=%s checked_bytes=%zu profile=%s depth_format=%d\n",
           argv[1], properties.deviceName, checked, profile, depth.format);

    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    for (unsigned i = 0; i < 2; i++) {
        vkDestroyImageView(device, targets[i].view, NULL);
        vkDestroyImage(device, targets[i].image, NULL);
        vkFreeMemory(device, targets[i].memory, NULL);
    }
    if (use_depth) {
        vkDestroyImageView(device, depth.image.view, NULL);
        vkDestroyImage(device, depth.image.image, NULL);
        vkFreeMemory(device, depth.image.memory, NULL);
    }
    vkUnmapMemory(device, readback.memory);
    vkDestroyBuffer(device, readback.handle, NULL);
    vkFreeMemory(device, readback.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
