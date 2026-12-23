/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_VK_VIEWPORT_ERROR"
#include "vulkan-render-test.h"

#ifdef WINETONG_VENUS_VIEWPORT
#include "vn_viewport.h"
#endif

enum { WIDTH = 32, HEIGHT = 16, PIXEL_BYTES = 4, COLOR_BYTES = WIDTH * HEIGHT * PIXEL_BYTES };
static const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
static const VkFormat depth_format = VK_FORMAT_D32_SFLOAT;

struct scene {
    float viewports[2][4];
    float scissors[2][4];
    float depth_range[2][2];
    float depth[4];
    float target[4];
};

static const struct scene scenes[] = {
    {
        .viewports = { { 1, 1, 16, 10 }, { 12, 4, 16, 10 } },
        .scissors = { { 0, 2, 18, 11 }, { 13, 3, 29, 15 } },
        .depth_range = { { 0.5, 1 }, { 0, 0.5 } },
        .depth = { 0.5, 0.5 },
        .target = { WIDTH, HEIGHT, 0, 0 },
    },
    {
        .viewports = { { 4, 15, 18, -11 }, { 14, 2, 16, 9 } },
        .scissors = { { 5, 3, 20, 14 }, { 15, 3, 29, 11 } },
        .depth_range = { { 0.5, 0 }, { 0.25, 0.5 } },
        .depth = { 0.75, 1.25 },
        .target = { WIDTH, HEIGHT, 2, 0 },
    },
    {
        .viewports = { { 0, 2, 12, 10 }, { 17, 15, 14, -7 } },
        .scissors = { { 1, 2, 12, 12 }, { 18, 8, 30, 14 } },
        .depth_range = { { 0.25, 0.5 }, { 0.375, 0.375 } },
        .depth = { -0.25, 0.75 },
        .target = { WIDTH, HEIGHT, 4, 0 },
    },
};

static void scene_viewports(const struct scene *scene, VkViewport views[2], VkRect2D scissors[2])
{
    for (unsigned int i = 0; i < 2; ++i) {
        const float *v = scene->viewports[i], *s = scene->scissors[i];
        views[i] = (VkViewport) { .x = v[0], .y = v[1], .width = v[2], .height = v[3],
            .minDepth = scene->depth_range[i][0], .maxDepth = scene->depth_range[i][1] };
        scissors[i] = (VkRect2D) { .offset = { s[0], s[1] }, .extent = { s[2] - s[0], s[3] - s[1] } };
    }
}

#ifdef WINETONG_VENUS_VIEWPORT
struct viewport_uniforms {
    struct buffer buffer;
    VkDescriptorSetLayout layout;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    uint32_t stride;
};

static struct viewport_uniforms create_viewport_uniforms(VkPhysicalDevice physical, VkDevice device,
    VkDeviceSize alignment, VkShaderStageFlagBits stage)
{
    const unsigned int count = sizeof(scenes) / sizeof(scenes[0]);
    require(alignment && alignment <= UINT32_MAX / count, "viewport-table-alignment");
    const VkDeviceSize stride = (sizeof(struct vn_viewport_table) + alignment - 1) & ~(alignment - 1);
    require(stride <= UINT32_MAX / count, "viewport-table-stride");
    struct viewport_uniforms uniforms = {
        .stride = stride, .buffer = create_buffer(physical, device, stride * count, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT),
    };
    const VkViewport host = { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 };
    for (unsigned int i = 0; i < count; ++i) {
        VkViewport views[2];
        VkRect2D scissors[2];
        struct vn_viewport_table table;
        scene_viewports(&scenes[i], views, scissors);
        require(vn_viewport_build_table(&table, &host, 2, views, scissors), "viewport-table");
        memcpy((uint8_t *)uniforms.buffer.data + i * stride, &table, sizeof(table));
    }

    const VkDescriptorSetLayoutBinding binding = { .binding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .stageFlags = stage };
    const VkDescriptorSetLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding };
    check(vkCreateDescriptorSetLayout(device, &layout, NULL, &uniforms.layout), "viewport-set-layout");
    const VkDescriptorPoolSize pool_size = { .type = binding.descriptorType, .descriptorCount = 1 };
    const VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size };
    check(vkCreateDescriptorPool(device, &pool, NULL, &uniforms.pool), "viewport-set-pool");
    const VkDescriptorSetAllocateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = uniforms.pool, .descriptorSetCount = 1, .pSetLayouts = &uniforms.layout };
    check(vkAllocateDescriptorSets(device, &set, &uniforms.set), "viewport-set");
    const VkDescriptorBufferInfo data = { .buffer = uniforms.buffer.handle, .range = sizeof(struct vn_viewport_table) };
    const VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = uniforms.set, .descriptorType = binding.descriptorType, .descriptorCount = 1, .pBufferInfo = &data };
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return uniforms;
}

static void destroy_viewport_uniforms(VkDevice device, const struct viewport_uniforms *uniforms)
{
    vkDestroyDescriptorPool(device, uniforms->pool, NULL);
    vkDestroyDescriptorSetLayout(device, uniforms->layout, NULL);
    vkUnmapMemory(device, uniforms->buffer.memory);
    vkDestroyBuffer(device, uniforms->buffer.handle, NULL);
    vkFreeMemory(device, uniforms->buffer.memory, NULL);
}

static VkShaderModuleCreateInfo lower_module(const char *path)
{
    const VkShaderModuleCreateInfo original = read_shader_code(path);
    VkShaderModuleCreateInfo code;
    const VkResult result = vn_viewport_lower(&original, 0, 0, &code);
    free((void *)original.pCode);
    check(result, "viewport-shader-lowering");
    return code;
}
#endif

static VkShaderModule load_viewport_shader(VkDevice device, const char *path,
                                            const VkShaderModuleCreateInfo *code)
{
    if (!code->pCode)
        return load_shader(device, path);
    VkShaderModule shader;
    check(vkCreateShaderModule(device, code, NULL, &shader), "viewport-shader-module");
    return shader;
}

enum viewport_state { FIXED_COUNT, DYNAMIC_COUNT, STATIC_VIEWPORTS };

static VkPipeline pipeline(VkDevice device, VkPipelineLayout layout, VkShaderModule vertex,
                           VkShaderModule fragment, VkShaderModule geometry,
                           const VkShaderModuleCreateInfo *vertex_code,
                           const VkShaderModuleCreateInfo *geometry_code, int native,
                           enum viewport_state state)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .pNext = vertex_code, .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fragment, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_GEOMETRY_BIT,
          .pNext = geometry_code, .module = geometry, .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo input = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
    const uint32_t count = state == DYNAMIC_COUNT ? 0 : native ? 2 : 1;
    VkViewport views[2];
    VkRect2D scissors[2];
    if (state == STATIC_VIEWPORTS)
        scene_viewports(&scenes[0], views, scissors);
    const VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = count, .scissorCount = count,
        .pViewports = state == STATIC_VIEWPORTS ? views : NULL,
        .pScissors = state == STATIC_VIEWPORTS ? scissors : NULL };
    const VkDynamicState dynamic_states[] = {
        state == DYNAMIC_COUNT ? VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT : VK_DYNAMIC_STATE_VIEWPORT,
        state == DYNAMIC_COUNT ? VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT : VK_DYNAMIC_STATE_SCISSOR,
    };
    const VkPipelineDynamicStateCreateInfo dynamic = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dynamic_states };
    const VkPipelineMultisampleStateCreateInfo samples = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineDepthStencilStateCreateInfo depth = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS };
    const VkPipelineColorBlendAttachmentState attachment = { .colorWriteMask = 15 };
    const VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment };
    const VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1, .pColorAttachmentFormats = &color_format, .depthAttachmentFormat = depth_format };
    const VkGraphicsPipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering, .stageCount = geometry || geometry_code ? 3 : 2,
        .pStages = stages, .pVertexInputState = &input,
        .pInputAssemblyState = &assembly, .pRasterizationState = &raster, .pViewportState = &viewport,
        .pMultisampleState = &samples, .pColorBlendState = &blend, .pDepthStencilState = &depth,
        .pDynamicState = state == STATIC_VIEWPORTS ? NULL : &dynamic, .layout = layout };
    VkPipeline result;
    check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &result), "graphics-pipeline");
    return result;
}

static void set_viewports(VkCommandBuffer cmd, const struct scene *scene, int native,
                          enum viewport_state state, int update_second)
{
    VkViewport views[2] = { { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 } };
    VkRect2D scissors[2] = { { .extent = { WIDTH, HEIGHT } } };
    if (native)
        scene_viewports(scene, views, scissors);
    if (state == DYNAMIC_COUNT) {
        vkCmdSetViewportWithCount(cmd, 2, views);
        vkCmdSetScissorWithCount(cmd, 2, scissors);
    } else if (state == FIXED_COUNT) {
        vkCmdSetViewport(cmd, 0, native ? 2 : 1, views);
        vkCmdSetScissor(cmd, 0, native ? 2 : 1, scissors);
        if (update_second) {
            /* A later partial update of slot 1 must leave slot 0 alone. */
            const VkViewport unused_view = { .width = WIDTH, .height = HEIGHT, .maxDepth = 1 };
            const VkRect2D unused_scissor = { .extent = { WIDTH, HEIGHT } };
            vkCmdSetViewport(cmd, 1, 1, &unused_view);
            vkCmdSetScissor(cmd, 1, 1, &unused_scissor);
        }
    }
}

struct differences {
    unsigned int color;
    unsigned int depth;
    unsigned int padding;
};

static struct differences compare_pixels(const uint8_t *pixels, const uint8_t *depths,
                                         size_t depth_pitch, int clear_only,
                                         const struct scene *draw_scenes, unsigned int draw_count,
                                         unsigned int view_count, int mixed)
{
    struct differences differences = { 0 };
    unsigned int zero_color = 0, unwritten_color = 0;
    uint64_t color_hash = UINT64_C(14695981039346656037);
    uint64_t depth_hash = color_hash;
    for (unsigned int y = 0; y < HEIGHT; ++y) {
        for (unsigned int x = 0; x < WIDTH; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            unsigned int color = clear_only ? 5 : 0;
            float depth = 1;
            for (unsigned int draw = 0; draw < draw_count; ++draw) {
                const struct scene *scene = &draw_scenes[draw];
                const unsigned int active_views = mixed && draw == 1 ? 1 : view_count;
                for (unsigned int i = 0; i < active_views; ++i) {
                    const float *v = scene->viewports[i], *s = scene->scissors[i];
                    const float top = v[3] < 0 ? v[1] + v[3] : v[1];
                    const float bottom = v[3] < 0 ? v[1] : v[1] + v[3];
                    const float z = scene->depth[i];
                    const float *range = scene->depth_range[i];
                    const float window_z = range[0] + (range[1] - range[0]) * z;
                    if (px >= v[0] && py >= top && px < v[0] + v[2] && py < bottom &&
                        px >= s[0] && py >= s[1] && px < s[2] && py < s[3] &&
                        z >= 0 && z <= 1 && window_z < depth) {
                        depth = window_z;
                        color = 2 * draw + i + 1;
                    }
                }
            }
            const uint8_t expected[] = { color & 1 ? 255 : 0, color & 2 ? 255 : 0, color & 4 ? 255 : 0, 255 };
            const size_t offset = PIXEL_BYTES * (y * WIDTH + x);
            const uint8_t *actual = pixels + offset;
            const uint8_t *actual_depth_bytes = depths + y * depth_pitch + x * sizeof(float);
            zero_color += !(actual[0] | actual[1] | actual[2] | actual[3]);
            unwritten_color += !memcmp(actual, (const uint8_t[]){ 0xa5, 0xa5, 0xa5, 0xa5 }, PIXEL_BYTES);
            for (size_t i = 0; i < PIXEL_BYTES; ++i) {
                color_hash = (color_hash ^ actual[i]) * UINT64_C(1099511628211);
                depth_hash = (depth_hash ^ actual_depth_bytes[i]) * UINT64_C(1099511628211);
            }
            if (memcmp(actual, expected, sizeof(expected)) != 0) {
                if (differences.color++ == 0)
                    printf("WINETONG_VK_VIEWPORT_PIXEL x=%u y=%u actual=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                        x, y, actual[0], actual[1], actual[2], actual[3],
                        expected[0], expected[1], expected[2], expected[3]);
            }
            float actual_depth;
            memcpy(&actual_depth, actual_depth_bytes, sizeof(actual_depth));
            const float error = actual_depth - depth;
            if (!(error >= -0.000001f && error <= 0.000001f)) {
                if (differences.depth++ == 0)
                    printf("WINETONG_VK_VIEWPORT_DEPTH x=%u y=%u actual=%.8f expected=%.8f\n",
                        x, y, actual_depth, depth);
            }
        }
        for (size_t i = WIDTH * sizeof(float); i < depth_pitch; ++i)
            differences.padding += depths[y * depth_pitch + i] != 0xa5;
    }
    printf("WINETONG_VK_VIEWPORT_READBACK zero_color=%u unwritten_color=%u color_hash=%016llx depth_hash=%016llx\n",
           zero_color, unwritten_color, (unsigned long long)color_hash, (unsigned long long)depth_hash);
    return differences;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    require(argc >= 4, "usage: viewport-probe VERTEX_SPV FRAGMENT_SPV native|remap|zero|lowered [GEOMETRY_SPV]"
            " [--separate] [--depth-first] [--clear] [--aligned] [--copy-barrier] [--stage-depth]"
            " [--padded] [--copy2] [--inline-vertex] [--inline-geometry] [--static|--with-count|--mixed]");
    const int default_view = !strcmp(argv[3], "zero");
    const int native = default_view || !strcmp(argv[3], "native");
    const int lowered = !strcmp(argv[3], "lowered");
    require(native || lowered || !strcmp(argv[3], "remap"), "viewport-mode");
#ifndef WINETONG_VENUS_VIEWPORT
    require(!lowered, "viewport-lowering-build");
#endif
    const char *geometry_path = NULL;
    int separate = 0, depth_first = 0, clear_only = 0;
    int align_depth = 0, copy_barrier = 0, stage_depth = 0;
    int padded = 0, copy2 = 0, inline_vertex = 0, inline_geometry = 0, mixed = 0;
    enum viewport_state state = FIXED_COUNT;
    for (int i = 4; i < argc; ++i) {
        if (!strcmp(argv[i], "--separate"))
            separate = 1;
        else if (!strcmp(argv[i], "--depth-first"))
            depth_first = 1;
        else if (!strcmp(argv[i], "--clear"))
            clear_only = 1;
        else if (!strcmp(argv[i], "--aligned"))
            align_depth = 1;
        else if (!strcmp(argv[i], "--copy-barrier"))
            copy_barrier = 1;
        else if (!strcmp(argv[i], "--stage-depth"))
            stage_depth = 1;
        else if (!strcmp(argv[i], "--padded"))
            padded = 1;
        else if (!strcmp(argv[i], "--copy2"))
            copy2 = 1;
        else if (!strcmp(argv[i], "--inline-vertex"))
            inline_vertex = 1;
        else if (!strcmp(argv[i], "--inline-geometry"))
            inline_geometry = 1;
        else if (!strcmp(argv[i], "--static") && native && state == FIXED_COUNT)
            state = STATIC_VIEWPORTS;
        else if (!strcmp(argv[i], "--with-count") && native && state == FIXED_COUNT)
            state = DYNAMIC_COUNT;
        else if (!strcmp(argv[i], "--mixed"))
            mixed = 1;
        else {
            require(!geometry_path && argv[i][0] != '-', "probe-option");
            geometry_path = argv[i];
        }
    }
    const int use_geometry = geometry_path != NULL;
    require(!(separate && stage_depth), "stage-and-separate");
    require(!inline_geometry || use_geometry, "inline-geometry-path");
    require(!mixed || (native && !default_view && use_geometry && state == FIXED_COUNT),
            "mixed-pipeline-mode");
    const char *stage = use_geometry ? "geometry" : "vertex";
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong viewport mapping", .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumeration = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (enumeration == VK_SUCCESS || enumeration == VK_INCOMPLETE), "physical-device");
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf("WINETONG_VK_VIEWPORT_DEVICE gpu=%s maxViewports=%u maxClipDistances=%u mode=%s stage=%s\n",
           properties.deviceName, properties.limits.maxViewports, properties.limits.maxClipDistances, argv[3], stage);
    printf("WINETONG_VK_VIEWPORT_COPY offset_alignment=%llu row_alignment=%llu\n",
           (unsigned long long)properties.limits.optimalBufferCopyOffsetAlignment,
           (unsigned long long)properties.limits.optimalBufferCopyRowPitchAlignment);
    VkFormatProperties depth_properties;
    vkGetPhysicalDeviceFormatProperties(physical, depth_format, &depth_properties);
    const VkFormatFeatureFlags depth_features = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    require((depth_properties.optimalTilingFeatures & depth_features) == depth_features, "depth-format");
    require(native ? properties.limits.maxViewports >= 2 : properties.limits.maxClipDistances >= 6,
            "viewport-or-clip-limit");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));
    require(queues != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t family = 0;
    for (; family < count; ++family)
        if (queues[family].queueCount && (queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            break;
    free(queues);
    require(family < count, "graphics-queue");

    VkPhysicalDeviceVulkan13Features vk13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = VK_TRUE };
    VkPhysicalDeviceVulkan12Features vk12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &vk13, .shaderOutputViewportIndex = native && !use_geometry && !default_view };
    const char *extension = NULL;
#ifdef VK_KHR_maintenance5
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
    };
    if (inline_vertex || inline_geometry) {
        VkPhysicalDeviceFeatures2 available = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &maintenance,
        };
        vkGetPhysicalDeviceFeatures2(physical, &available);
        require(maintenance.maintenance5, "maintenance5");
        maintenance.pNext = &vk13;
        vk12.pNext = &maintenance;
        extension = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
    }
#else
    require(!inline_vertex && !inline_geometry, "maintenance5-headers");
#endif
    const VkPhysicalDeviceFeatures features = { .multiViewport = native, .shaderClipDistance = !native,
        .geometryShader = use_geometry };
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &vk12,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features,
        .enabledExtensionCount = extension != NULL, .ppEnabledExtensionNames = extension ? &extension : NULL };
    VkDevice device;
    check(vkCreateDevice(physical, &create, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    const VkExtent3D extent = { WIDTH, HEIGHT, 1 };
    const struct target target = create_target(physical, device, color_format, extent);
    const struct target depth = create_attachment(physical, device, depth_format, extent,
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    const size_t depth_offset = align_depth ? 4096 : COLOR_BYTES;
    const uint32_t depth_row_length = padded ? WIDTH + 8 : WIDTH;
    const size_t depth_pitch = depth_row_length * sizeof(float);
    const size_t depth_size = depth_pitch * HEIGHT;
    const size_t readback_size = separate ? COLOR_BYTES : depth_offset + depth_size;
    const struct buffer readback = create_buffer(physical, device, readback_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer depth_readback = separate || stage_depth
        ? create_buffer(physical, device, separate ? depth_size : COLOR_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                        (stage_depth ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : 0)) : readback;
    memset(readback.data, 0xa5, readback_size);
    if (separate || stage_depth)
        memset(depth_readback.data, 0xa5, separate ? depth_size : COLOR_BYTES);
    const VkShaderStageFlags push_stages = VK_SHADER_STAGE_VERTEX_BIT |
        (use_geometry ? VK_SHADER_STAGE_GEOMETRY_BIT : 0);
    const VkPushConstantRange constants = { .stageFlags = push_stages, .size = sizeof(struct scene) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &constants };
#ifdef WINETONG_VENUS_VIEWPORT
    struct viewport_uniforms uniforms;
    if (lowered) {
        uniforms = create_viewport_uniforms(physical, device, properties.limits.minUniformBufferOffsetAlignment,
            use_geometry ? VK_SHADER_STAGE_GEOMETRY_BIT : VK_SHADER_STAGE_VERTEX_BIT);
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &uniforms.layout;
    }
#endif
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "pipeline-layout");
    VkShaderModuleCreateInfo vertex_code = {0}, geometry_code = {0};
#ifdef WINETONG_VENUS_VIEWPORT
    if (lowered) {
        if (use_geometry)
            geometry_code = lower_module(geometry_path);
        else
            vertex_code = lower_module(argv[1]);
    }
#endif
    if (inline_vertex && !vertex_code.pCode)
        vertex_code = read_shader_code(argv[1]);
    if (inline_geometry && !geometry_code.pCode)
        geometry_code = read_shader_code(geometry_path);
    VkShaderModule vertex = inline_vertex ? VK_NULL_HANDLE : load_viewport_shader(device, argv[1], &vertex_code);
    VkShaderModule fragment = load_shader(device, argv[2]);
    VkShaderModule geometry = use_geometry && !inline_geometry
        ? load_viewport_shader(device, geometry_path, &geometry_code) : VK_NULL_HANDLE;
    VkPipeline graphics = pipeline(device, layout, vertex, fragment, geometry,
        inline_vertex ? &vertex_code : NULL, inline_geometry ? &geometry_code : NULL, native, state);
    VkPipeline ordinary = VK_NULL_HANDLE;
    if (mixed)
        ordinary = pipeline(device, layout, vertex, fragment, VK_NULL_HANDLE,
            inline_vertex ? &vertex_code : NULL, NULL, native, state);
    free((void *)geometry_code.pCode);
    free((void *)vertex_code.pCode);
    vkDestroyShaderModule(device, geometry, NULL);
    vkDestroyShaderModule(device, fragment, NULL);
    vkDestroyShaderModule(device, vertex, NULL);
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    VkImageMemoryBarrier images[] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .image = target.image,
          .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .image = depth.image,
          .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
          .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 } },
    };
    const VkPipelineStageFlags attachment_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, attachment_stages,
                         0, 0, NULL, 0, NULL, 2, images);
    const VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = target.view, .imageLayout = images[0].newLayout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = { clear_only, 0, clear_only, 1 } };
    const VkRenderingAttachmentInfo depth_attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = depth.view, .imageLayout = images[1].newLayout, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.depthStencil = { 1.0f, 0 } };
    const VkRenderingInfo render = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = { WIDTH, HEIGHT },
        .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &attachment,
        .pDepthAttachment = &depth_attachment };
    vkCmdBeginRendering(cmd, &render);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, graphics);
    const unsigned int draw_count = clear_only ? 0 : state == STATIC_VIEWPORTS ? 1 : sizeof(scenes) / sizeof(scenes[0]);
    struct scene draw_scenes[sizeof(scenes) / sizeof(scenes[0])];
    memcpy(draw_scenes, scenes, sizeof(draw_scenes));
    if (mixed) {
        draw_scenes[1] = draw_scenes[0];
        draw_scenes[1].depth[0] = 0.25f;
        draw_scenes[1].target[2] = 2;
    }
    for (unsigned int i = 0; i < draw_count; ++i) {
        if (mixed && i == 1) {
            /* No viewport command between the two different pipelines. */
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ordinary);
        } else {
            if (mixed && i == 2)
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, graphics);
            set_viewports(cmd, &draw_scenes[i], native, state, default_view);
        }
#ifdef WINETONG_VENUS_VIEWPORT
        if (lowered) {
            const uint32_t offset = i * uniforms.stride;
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &uniforms.set, 1, &offset);
        }
#endif
        vkCmdPushConstants(cmd, layout, push_stages, 0, sizeof(draw_scenes[i]), &draw_scenes[i]);
        vkCmdDraw(cmd, default_view || (mixed && i == 1) ? 3 : 6, 1, 0, 0);
    }
    vkCmdEndRendering(cmd);
    for (unsigned int i = 0; i < 2; ++i) {
        images[i].oldLayout = images[i].newLayout;
        images[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        images[i].srcAccessMask = images[i].dstAccessMask;
        images[i].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    }
    vkCmdPipelineBarrier(cmd, attachment_stages, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 2, images);
    const VkMemoryBarrier transfers = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
    for (unsigned int n = 0; n < 2; ++n) {
        const unsigned int i = depth_first ? 1 - n : n;
        const VkBufferImageCopy copy = { .bufferOffset = i && !separate && !stage_depth ? depth_offset : 0,
            .bufferRowLength = i && padded && !stage_depth ? depth_row_length : 0,
            .imageSubresource = { images[i].subresourceRange.aspectMask, 0, 0, 1 }, .imageExtent = extent };
        if (n && copy_barrier)
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 1, &transfers, 0, NULL, 0, NULL);
        const VkBuffer buffer = i ? depth_readback.handle : readback.handle;
        if (copy2) {
            const VkBufferImageCopy2 region = { .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
                .bufferOffset = copy.bufferOffset, .bufferRowLength = copy.bufferRowLength,
                .imageSubresource = copy.imageSubresource, .imageExtent = copy.imageExtent };
            const VkCopyImageToBufferInfo2 info = { .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
                .srcImage = images[i].image, .srcImageLayout = images[i].newLayout,
                .dstBuffer = buffer, .regionCount = 1, .pRegions = &region };
            vkCmdCopyImageToBuffer2(cmd, &info);
        } else {
            vkCmdCopyImageToBuffer(cmd, images[i].image, images[i].newLayout, buffer, 1, &copy);
        }
    }
    if (stage_depth) {
        VkBufferCopy copies[HEIGHT];
        const unsigned int count = padded ? HEIGHT : 1;
        for (unsigned int i = 0; i < count; ++i) {
            copies[i] = (VkBufferCopy){ .srcOffset = i * WIDTH * sizeof(float),
                .dstOffset = depth_offset + i * depth_pitch,
                .size = padded ? WIDTH * sizeof(float) : COLOR_BYTES };
        }
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &transfers, 0, NULL, 0, NULL);
        vkCmdCopyBuffer(cmd, depth_readback.handle, readback.handle, count, copies);
    }
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "fence");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, fence), "submit");
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)), "wait");
    const uint8_t *depth_pixels = separate ? depth_readback.data : readback.data;
    const struct differences differences = compare_pixels(readback.data,
        depth_pixels + (separate ? 0 : depth_offset), depth_pitch, clear_only,
        draw_scenes, draw_count, default_view ? 1 : 2, mixed);
    printf("WINETONG_VK_VIEWPORT_RESULT mode=%s mismatches=%u depth_mismatches=%u stage=%s "
           "draws=%u pixels=%u separate=%d depth_first=%d padding_mismatches=%u copy2=%d\n",
           argv[3], differences.color, differences.depth, stage, draw_count,
           (unsigned int)(WIDTH * HEIGHT), separate, depth_first, differences.padding, copy2);
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    vkUnmapMemory(device, readback.memory);
    vkDestroyBuffer(device, readback.handle, NULL);
    vkFreeMemory(device, readback.memory, NULL);
    if (separate || stage_depth) {
        vkUnmapMemory(device, depth_readback.memory);
        vkDestroyBuffer(device, depth_readback.handle, NULL);
        vkFreeMemory(device, depth_readback.memory, NULL);
    }
    vkDestroyPipeline(device, graphics, NULL);
    vkDestroyPipeline(device, ordinary, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
#ifdef WINETONG_VENUS_VIEWPORT
    if (lowered)
        destroy_viewport_uniforms(device, &uniforms);
#endif
    vkDestroyImageView(device, target.view, NULL);
    vkDestroyImage(device, target.image, NULL);
    vkFreeMemory(device, target.memory, NULL);
    vkDestroyImageView(device, depth.view, NULL);
    vkDestroyImage(device, depth.image, NULL);
    vkFreeMemory(device, depth.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return differences.color || differences.depth || differences.padding;
}
