/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_TESS_STAGE_STATISTICS"
#include "vulkan-render-test.h"
#include <stddef.h>

enum { CAPTURE_SIZE = 65536, INDEX_COUNT = 12, INSTANCES = 2 };

struct results {
    uint64_t written, generated, xfb_available;
    uint64_t vertex, geometry, emitted, hull, domain, statistics_available;
};

struct probe {
    VkDevice device;
    VkQueue queue;
    VkCommandBuffer cmd;
    VkPipelineLayout layout;
    VkQueryPool xfb, statistics;
    struct buffer indices, capture, readback;
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind_capture;
    PFN_vkCmdBeginTransformFeedbackEXT begin_capture;
    PFN_vkCmdEndTransformFeedbackEXT end_capture;
};

static VkShaderModule load_stage(VkDevice device, const char *dir, const char *domain, const char *name)
{
    char file[4096];
    int length = snprintf(file, sizeof(file), "%s/%s%s%s.spv", dir, domain, *domain ? "." : "", name);
    require(length > 0 && (size_t)length < sizeof(file), "shader-path");
    return load_shader(device, file);
}

static VkPipeline create_pipeline(const struct probe *probe, const char *directory, const char *domain,
                                  const char *evaluation, int geometry)
{
    VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = load_stage(probe->device, directory, "", "vert"), .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
          .module = load_stage(probe->device, directory, domain, "tesc"), .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
          .module = load_stage(probe->device, directory, domain, evaluation), .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_GEOMETRY_BIT,
          .module = geometry ? load_stage(probe->device, directory, domain, "geom") : VK_NULL_HANDLE, .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo vertex = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
    };
    const VkPipelineTessellationStateCreateInfo tessellation = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, .patchControlPoints = 4,
    };
    const VkPipelineRasterizationStateCreateInfo rasterization = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .rasterizerDiscardEnable = VK_TRUE,
        .lineWidth = 1.0f,
    };
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering,
        .stageCount = geometry ? 4 : 3, .pStages = stages, .pVertexInputState = &vertex, .pInputAssemblyState = &assembly,
        .pTessellationState = &tessellation, .pRasterizationState = &rasterization, .layout = probe->layout,
    };
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(probe->device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "pipeline");
    for (uint32_t i = 0; i < info.stageCount; ++i)
        vkDestroyShaderModule(probe->device, stages[i].module, NULL);
    return pipeline;
}

static struct results capture(const struct probe *probe, VkPipeline pipeline)
{
    const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT |
                                     VK_QUERY_RESULT_WAIT_BIT;
    const VkDeviceSize xfb_size = offsetof(struct results, vertex);
    const VkDeviceSize statistics_size = sizeof(struct results) - xfb_size;
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { .extent = { 1, 1 } }, .layerCount = 1,
    };
    VkCommandBuffer cmd = probe->cmd;
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    vkCmdResetQueryPool(cmd, probe->xfb, 0, 1);
    if (probe->statistics)
        vkCmdResetQueryPool(cmd, probe->statistics, 0, 1);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindIndexBuffer(cmd, probe->indices.handle, 0, VK_INDEX_TYPE_UINT16);
    const VkDeviceSize offset = 0;
    const VkDeviceSize size = CAPTURE_SIZE;
    probe->bind_capture(cmd, 0, 1, &probe->capture.handle, &offset, &size);
    if (probe->statistics)
        vkCmdBeginQuery(cmd, probe->statistics, 0, 0);
    vkCmdBeginQuery(cmd, probe->xfb, 0, 0);
    probe->begin_capture(cmd, 0, 0, NULL, NULL);
    vkCmdDrawIndexed(cmd, INDEX_COUNT, INSTANCES, 0, 0, 0);
    probe->end_capture(cmd, 0, 0, NULL, NULL);
    vkCmdEndQuery(cmd, probe->xfb, 0);
    if (probe->statistics)
        vkCmdEndQuery(cmd, probe->statistics, 0);
    vkCmdEndRendering(cmd);
    vkCmdCopyQueryPoolResults(cmd, probe->xfb, 0, 1, probe->readback.handle, 0, xfb_size, flags);
    if (probe->statistics)
        vkCmdCopyQueryPoolResults(cmd, probe->statistics, 0, 1, probe->readback.handle, xfb_size, statistics_size, flags);
    const VkMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    check(vkQueueSubmit(probe->queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(probe->queue), "wait");

    struct results host = { 0 };
    check(vkGetQueryPoolResults(probe->device, probe->xfb, 0, 1, xfb_size, &host, xfb_size, flags), "xfb-result");
    const struct results *copy = probe->readback.data;
    require(host.xfb_available && copy->xfb_available && host.written == copy->written &&
            host.generated == copy->generated, "xfb-host-copy");
    if (probe->statistics) {
        check(vkGetQueryPoolResults(probe->device, probe->statistics, 0, 1, statistics_size,
                                   &host.vertex, statistics_size, flags), "statistics-result");
        require(host.statistics_available && copy->statistics_available && host.vertex == copy->vertex &&
                host.geometry == copy->geometry && host.emitted == copy->emitted &&
                host.hull == copy->hull && host.domain == copy->domain, "statistics-host-copy");
    }
    return host;
}

static void run_domain(const struct probe *probe, const char *directory, const char *domain)
{
    static const char *const variants[] = { "capture.tese", "points.tese", "plain.tese" };
    static const char *const names[] = { "normal", "points", "geometry" };
    struct results results[3];
    for (unsigned i = 0; i < 3; ++i) {
        VkPipeline pipeline = create_pipeline(probe, directory, domain, variants[i], i == 2);
        results[i] = capture(probe, pipeline);
        vkDestroyPipeline(probe->device, pipeline, NULL);
        const struct results *r = &results[i];
        printf(VULKAN_TEST_TAG " domain=%s mode=%s xfb=%llu written=%llu vs=%llu hs=%llu ds=%llu gs=%llu emitted=%llu\n",
               domain, names[i], (unsigned long long)r->generated, (unsigned long long)r->written,
               (unsigned long long)r->vertex, (unsigned long long)r->hull, (unsigned long long)r->domain,
               (unsigned long long)r->geometry, (unsigned long long)r->emitted);
        require(r->generated && r->written == r->generated, "capture-capacity");
        if (probe->statistics)
            require(r->vertex >= 6 * INSTANCES && r->hull == 3 * INSTANCES, "vertex-and-hull");
    }
    require(results[2].generated == 2 * results[0].generated, "same-tessellator-geometry-input");
    if (!strcmp(domain, "lines")) {
        // Four non-culled patches, two lines per patch, five segments per line.
        require(results[0].generated == 40 && results[1].generated == 48, "isoline-counts");
    }
    if (probe->statistics) {
        require(results[2].geometry == results[0].generated && results[2].emitted == results[2].generated,
                "geometry-reference");
        require(results[1].domain == results[1].generated, "point-mode-reference");
        printf(VULKAN_TEST_TAG " domain=%s ds_matches_point_mode=%d\n", domain,
               results[0].domain == results[1].generated && results[2].domain == results[1].generated);
    }
}

static void destroy_buffer(VkDevice device, struct buffer buffer)
{
    vkUnmapMemory(device, buffer.memory);
    vkDestroyBuffer(device, buffer.handle, NULL);
    vkFreeMemory(device, buffer.memory, NULL);
}

int main(int argc, char **argv)
{
    require(argc == 2, "usage: venus-tessellation-statistics SPIRV-directory");
    const VkApplicationInfo application = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application,
    };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, NULL), "count-devices");
    require(count == 1, "select-one-icd");
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical");
    VkPhysicalDeviceTransformFeedbackPropertiesEXT xfb_properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT,
    };
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &xfb_properties,
    };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    require(xfb_properties.transformFeedbackQueries && xfb_properties.maxTransformFeedbackBufferSize >= CAPTURE_SIZE,
            "xfb-query-support");
    VkPhysicalDeviceDynamicRenderingFeatures rendering = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
    };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, .pNext = &rendering,
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &xfb };
    vkGetPhysicalDeviceFeatures2(physical, &features);
    require(xfb.transformFeedback && rendering.dynamicRendering && features.features.tessellationShader &&
            features.features.geometryShader && features.features.shaderTessellationAndGeometryPointSize, "device-features");
    xfb.geometryStreams = VK_FALSE;
    const int native = features.features.pipelineStatisticsQuery;
    features.features = (VkPhysicalDeviceFeatures) {
        .tessellationShader = VK_TRUE, .geometryShader = VK_TRUE,
        .shaderTessellationAndGeometryPointSize = VK_TRUE, .pipelineStatisticsQuery = native,
    };

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++family;
    free(families);
    require(family < count, "graphics-queue");
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
        .queueCount = 1, .pQueuePriorities = &priority,
    };
    const char *extension = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &features,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &extension,
    };
    struct probe probe = { 0 };
    check(vkCreateDevice(physical, &device_info, NULL, &probe.device), "device");
    VkDevice device = probe.device;
    vkGetDeviceQueue(device, family, 0, &probe.queue);
    probe.bind_capture = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT");
    probe.begin_capture = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT");
    probe.end_capture = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT");
    require(probe.bind_capture && probe.begin_capture && probe.end_capture, "xfb-entry-points");
    const VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    check(vkCreatePipelineLayout(device, &layout, NULL, &probe.layout), "layout");
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "pool");
    const VkCommandBufferAllocateInfo command = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    check(vkAllocateCommandBuffers(device, &command, &probe.cmd), "command");
    const VkQueryPoolCreateInfo xfb_query = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, .queryCount = 1 };
    check(vkCreateQueryPool(device, &xfb_query, NULL, &probe.xfb), "xfb-pool");
    if (native) {
        const VkQueryPoolCreateInfo query = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = 1,
            .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS_BIT |
                VK_QUERY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES_BIT |
                VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_CONTROL_SHADER_PATCHES_BIT |
                VK_QUERY_PIPELINE_STATISTIC_TESSELLATION_EVALUATION_SHADER_INVOCATIONS_BIT };
        check(vkCreateQueryPool(device, &query, NULL, &probe.statistics), "statistics-pool");
    }
    const uint16_t indices[INDEX_COUNT] = { 0, 1, 0, 1, 2, 3, 2, 3, 4, 5, 4, 5 };
    probe.indices = create_buffer(physical, device, sizeof(indices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    memcpy(probe.indices.data, indices, sizeof(indices));
    probe.capture = create_buffer(physical, device, CAPTURE_SIZE, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT);
    probe.readback = create_buffer(physical, device, sizeof(struct results), VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    printf(VULKAN_TEST_TAG " device=%s native=%d\n", properties.properties.deviceName, native);
    run_domain(&probe, argv[1], "triangles");
    run_domain(&probe, argv[1], "quads");
    run_domain(&probe, argv[1], "lines");
    printf(VULKAN_TEST_TAG " PASS\n");

    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyQueryPool(device, probe.statistics, NULL);
    vkDestroyQueryPool(device, probe.xfb, NULL);
    vkDestroyPipelineLayout(device, probe.layout, NULL);
    destroy_buffer(device, probe.readback);
    destroy_buffer(device, probe.capture);
    destroy_buffer(device, probe.indices);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
