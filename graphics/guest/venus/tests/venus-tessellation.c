/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_TESSELLATION"
#include "vulkan-render-test.h"
#include <stdbool.h>

enum { WIDTH = 64, HEIGHT = 32, PIXEL_BYTES = 4, SIZE = WIDTH * HEIGHT * PIXEL_BYTES };
static const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;

static VkPipeline create_pipeline(VkDevice device, VkPipelineLayout layout,
                                  const VkShaderModule *shaders, bool dxvk, uint32_t patch_vertices,
                                  const VkShaderModuleCreateInfo *inline_shaders)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = shaders[0], .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .pNext = inline_shaders[1].pCode ? &inline_shaders[1] : NULL,
          .stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
          .module = shaders[1], .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .pNext = inline_shaders[2].pCode ? &inline_shaders[2] : NULL,
          .stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, .module = shaders[2], .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = shaders[3], .pName = "main" },
    };
    const VkVertexInputBindingDescription binding = { .stride = 3 * sizeof(float) };
    const VkVertexInputAttributeDescription attribute = { .format = VK_FORMAT_R32G32B32_SFLOAT };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = dxvk, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = dxvk, .pVertexAttributeDescriptions = &attribute,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
    };
    const VkPipelineTessellationStateCreateInfo tessellation = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, .patchControlPoints = patch_vertices,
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
    const VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkPipelineColorBlendAttachmentState attachment = { .colorWriteMask = 15 };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment,
    };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &format,
    };
    const VkGraphicsPipelineCreateInfo create = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
        .stageCount = 4, .pStages = stages, .pVertexInputState = &input, .pInputAssemblyState = &assembly,
        .pTessellationState = &tessellation, .pRasterizationState = &raster, .pViewportState = &viewport, .pMultisampleState = &multisample,
        .pColorBlendState = &blend, .layout = layout,
    };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &pipeline), "pipeline");
    return pipeline;
}

static void render(VkCommandBuffer cmd, VkPipeline pipeline, struct target target, VkBuffer buffer,
                   VkQueryPool queries, VkBuffer copied_queries, VkBuffer vertices, VkBuffer indirect,
                   VkDeviceSize query_size)
{
    const VkImageSubresourceRange range = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1 };
    VkImageMemoryBarrier image = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target.image, .subresourceRange = range,
    };
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 0, NULL, 0, NULL, 1, &image);
    const VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = target.view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { .extent = { WIDTH, HEIGHT } },
        .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &color,
    };
    if (queries)
        vkCmdResetQueryPool(cmd, queries, 0, 1);
    if (indirect) {
        const VkDrawIndirectCommand draw = { .vertexCount = 7, .instanceCount = 3 };
        vkCmdUpdateBuffer(cmd, indirect, 0, sizeof(draw), &draw);
        const VkMemoryBarrier params = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                             0, 1, &params, 0, NULL, 0, NULL);
    }
    vkCmdBeginRendering(cmd, &rendering);
    if (queries)
        vkCmdBeginQuery(cmd, queries, 0, 0);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDeviceSize vertex_offset = 0;
    if (vertices)
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &vertex_offset);
    if (indirect) {
        vkCmdDraw(cmd, 5, 2, 0, 0);
        vkCmdDrawIndirect(cmd, indirect, 0, 1, 0);
    } else {
        vkCmdDraw(cmd, vertices ? 8 : 1, 1, 0, 0);
    }
    if (queries)
        vkCmdEndQuery(cmd, queries, 0);
    vkCmdEndRendering(cmd);
    image.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    image.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &image);
    const VkBufferImageCopy copy = {
        .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1 },
        .imageExtent = { WIDTH, HEIGHT, 1 },
    };
    vkCmdCopyImageToBuffer(cmd, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
    if (queries)
        vkCmdCopyQueryPoolResults(cmd, queries, 0, 1, copied_queries, 0, query_size,
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    const VkMemoryBarrier memory = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &memory, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
}

int main(int argc, char **argv)
{
    const char *clip_option = getenv("WINETONG_TESS_CLIPPING_STATISTICS");
    const bool clipping_statistics = clip_option && !strcmp(clip_option, "1");
    const bool control_statistics = clipping_statistics || getenv("WINETONG_TESS_CONTROL_STATISTICS") != NULL;
    const bool inline_pair = argc == 6 && !strcmp(argv[5], "--dxvk-inline-pair");
    const bool inline_control = inline_pair || (argc == 6 && !strcmp(argv[5], "--dxvk-inline"));
    const bool inline_evaluation = inline_pair ||
        (argc == 6 && !strcmp(argv[5], "--dxvk-inline-evaluation"));
    const bool inline_shader = inline_control || inline_evaluation;
    const bool dxvk = inline_shader || (argc == 6 && !strcmp(argv[5], "--dxvk"));
    require(argc == 5 || dxvk,
            "usage: venus-tessellation VERTEX.spv CONTROL.spv EVALUATION.spv FRAGMENT.spv "
            "[--dxvk|--dxvk-inline|--dxvk-inline-evaluation|--dxvk-inline-pair]");
    require(!control_statistics || !dxvk, "control-statistics-shaders");
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
    };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, NULL), "count-devices");
    require(count == 1, "select-one-icd");
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queues-memory");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        family++;
    free(families);
    require(family < count, "graphics-queue");

    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
        .queueCount = 1, .pQueuePriorities = &priority,
    };
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .vulkanMemoryModel = VK_TRUE,
    };
    VkPhysicalDeviceVulkan11Features features11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .pNext = &features12, .shaderDrawParameters = VK_TRUE,
    };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT feedback = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
    };
    const VkPhysicalDeviceDynamicRenderingFeatures rendering = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, .dynamicRendering = VK_TRUE,
        .pNext = dxvk ? (void *)&features11 : clipping_statistics ? (void *)&feedback : NULL,
    };
    VkPhysicalDeviceFeatures available;
    vkGetPhysicalDeviceFeatures(physical, &available);
    require(available.tessellationShader, "tessellation");
    const char *extension = NULL;
    if (clipping_statistics) {
        VkPhysicalDeviceFeatures2 available2 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &feedback,
        };
        vkGetPhysicalDeviceFeatures2(physical, &available2);
        require(feedback.transformFeedback, "transform-feedback");
        feedback.geometryStreams = VK_FALSE;
        extension = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    }
#ifdef VK_KHR_maintenance5
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
    };
    if (inline_shader) {
        VkPhysicalDeviceFeatures2 available2 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &maintenance,
        };
        vkGetPhysicalDeviceFeatures2(physical, &available2);
        require(maintenance.maintenance5, "maintenance5");
        features12.pNext = &maintenance;
        extension = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
    }
#else
    require(!inline_shader, "maintenance5-headers");
#endif
    const VkPhysicalDeviceFeatures features = {
        .tessellationShader = VK_TRUE, .pipelineStatisticsQuery = available.pipelineStatisticsQuery,
        .shaderClipDistance = dxvk, .shaderCullDistance = dxvk,
    };
    printf(VULKAN_TEST_TAG " pipeline_statistics=%u\n", available.pipelineStatisticsQuery);
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &rendering,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features,
        .enabledExtensionCount = extension != NULL, .ppEnabledExtensionNames = extension ? &extension : NULL,
    };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "pipeline-layout");
    VkShaderModuleCreateInfo inline_shaders[4] = { 0 };
    VkShaderModule shaders[4] = { 0 };
    for (unsigned i = 0; i < 4; i++) {
        if ((i == 1 && inline_control) || (i == 2 && inline_evaluation)) {
            inline_shaders[i] = read_shader_code(argv[i + 1]);
            continue;
        }
        shaders[i] = load_shader(device, argv[i + 1]);
    }
    VkPipeline pipeline = create_pipeline(device, layout, shaders, dxvk, dxvk ? 4 : control_statistics ? 3 : 1,
                                          inline_shaders);
    for (unsigned i = 0; i < 4; i++) {
        free((void *)inline_shaders[i].pCode);
        vkDestroyShaderModule(device, shaders[i], NULL);
    }

    struct target target = create_target(physical, device, format, (VkExtent3D){ WIDTH, HEIGHT, 1 });
    struct buffer readback = create_buffer(physical, device, SIZE, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    uint64_t results[6];
    const size_t query_size = control_statistics ? (1 + clipping_statistics) * sizeof(uint64_t) : sizeof(results);
    struct buffer copied_queries = create_buffer(physical, device, query_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer indirect = control_statistics ?
        create_buffer(physical, device, sizeof(VkDrawIndirectCommand),
                      VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT) : (struct buffer) { 0 };
    struct buffer vertices = { 0 };
    if (dxvk) {
        const float points[][3] = {
            { -1.75f, -1.50f, 4 }, { -0.25f, -1.50f, -7 }, { -1.75f, 1.50f, -7 }, { -0.25f, 1.50f, 41 },
            { 0.25f, -1.50f, 0 }, { 1.75f, -1.50f, -7 }, { 0.25f, 1.50f, -7 }, { 1.75f, 1.50f, 97 },
        };
        vertices = create_buffer(physical, device, sizeof(points), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        memcpy(vertices.data, points, sizeof(points));
    }
    const VkQueryPoolCreateInfo query_info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
        .queryCount = 1, .pipelineStatistics = control_statistics ?
            (VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT |
             (clipping_statistics ? VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT : 0)) :
            (VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
            VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT |
            VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT),
    };
    VkQueryPool queries = VK_NULL_HANDLE;
    if (available.pipelineStatisticsQuery || control_statistics)
        check(vkCreateQueryPool(device, &query_info, NULL, &queries), "query-pool");
    const VkCommandPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
    };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo cmd_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "command");
    render(cmd, pipeline, target, readback.handle, queries, copied_queries.handle, vertices.handle, indirect.handle,
           query_size);
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");

    const uint8_t *pixels = readback.data;
    unsigned rows = 0, count_pixels = 0;
    for (unsigned y = 0; y < HEIGHT; y++) {
        uint64_t mask = 0;
        for (unsigned x = 0; x < WIDTH; x++) {
            if (pixels[(y * WIDTH + x) * PIXEL_BYTES + 3]) {
                mask |= UINT64_C(1) << x;
                count_pixels++;
            }
        }
        if (mask) {
            rows++;
            printf(VULKAN_TEST_TAG " row=%u mask=%016llx\n", y, (unsigned long long)mask);
        }
    }

    bool query_match = false;
    if (queries) {
        check(vkGetQueryPoolResults(device, queries, 0, 1, query_size, results, query_size,
                                   VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "get-statistics");
        const uint64_t *copied = copied_queries.data;
        if (control_statistics) {
            const unsigned hull = clipping_statistics;
            printf(VULKAN_TEST_TAG " counter=hull host=%llu copy=%llu expected=8\n",
                   (unsigned long long)results[hull], (unsigned long long)copied[hull]);
            query_match = results[hull] == 8 && copied[hull] == 8;
            if (clipping_statistics) {
                // Eight patches produce two isolines with four line segments apiece.
                printf(VULKAN_TEST_TAG " counter=clipping-input host=%llu copy=%llu expected=64\n",
                       (unsigned long long)results[0], (unsigned long long)copied[0]);
                query_match &= results[0] == 64 && copied[0] == 64;
            }
        } else {
            static const char *fields[] = { "vertices", "primitives", "vs", "fs", "hull", "domain" };
            for (unsigned i = 0; i < 6; i++)
                printf(VULKAN_TEST_TAG " counter=%s host=%llu copy=%llu\n", fields[i],
                       (unsigned long long)results[i], (unsigned long long)copied[i]);
            query_match = results[4] == (dxvk ? 2 : 1) && results[5] >= (dxvk ? 20 : 10) &&
                !memcmp(results, copied, sizeof(results));
        }
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    const bool image_match = rows == (dxvk ? 4 : 2) && count_pixels >= 92 && count_pixels <= 100;
    const bool success = image_match && query_match;
    printf(VULKAN_TEST_TAG " device=%s status=%d image=%d rows=%u pixels=%u\n",
           props.deviceName, !success, image_match, rows, count_pixels);

    vkDestroyQueryPool(device, queries, NULL);
    vkUnmapMemory(device, copied_queries.memory);
    vkDestroyBuffer(device, copied_queries.handle, NULL);
    vkFreeMemory(device, copied_queries.memory, NULL);
    if (indirect.handle) {
        vkUnmapMemory(device, indirect.memory);
        vkDestroyBuffer(device, indirect.handle, NULL);
        vkFreeMemory(device, indirect.memory, NULL);
    }
    if (vertices.handle) {
        vkUnmapMemory(device, vertices.memory);
        vkDestroyBuffer(device, vertices.handle, NULL);
        vkFreeMemory(device, vertices.memory, NULL);
    }
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyImageView(device, target.view, NULL);
    vkDestroyImage(device, target.image, NULL);
    vkFreeMemory(device, target.memory, NULL);
    vkUnmapMemory(device, readback.memory);
    vkDestroyBuffer(device, readback.handle, NULL);
    vkFreeMemory(device, readback.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return !success;
}
