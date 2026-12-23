/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Check individually the Vulkan feature bits used by DXVK diagnostics. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

struct feature {
    const char *name;
    const char *extension;
    VkStructureType type;
    size_t offset;
};

#define CORE(field) {#field, NULL, 0, offsetof(VkPhysicalDeviceFeatures2, features.field)}
#define EXT(structure_type, structure, extension_name, field) \
    {#field, extension_name, structure_type, offsetof(structure, field)}
#define VK11(field) EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, VkPhysicalDeviceVulkan11Features, NULL, field)
#define VK12(field) EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, VkPhysicalDeviceVulkan12Features, NULL, field)
#define VK13(field) EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, VkPhysicalDeviceVulkan13Features, NULL, field)
#define ROBUST(field) EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, \
    VkPhysicalDeviceRobustness2FeaturesEXT, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, field)
#define DIVISOR(field) EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, \
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME, field)
#define TRANSFORM_FEEDBACK(field) EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, \
    VkPhysicalDeviceTransformFeedbackFeaturesEXT, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME, field)

static const struct feature features[] = {
    CORE(robustBufferAccess), CORE(fullDrawIndexUint32), CORE(imageCubeArray),
    CORE(independentBlend), CORE(geometryShader), CORE(sampleRateShading),
    CORE(multiDrawIndirect), CORE(depthClamp), CORE(depthBiasClamp),
    CORE(fillModeNonSolid), CORE(depthBounds), CORE(wideLines), CORE(multiViewport),
    CORE(samplerAnisotropy), CORE(textureCompressionBC), CORE(occlusionQueryPrecise),
    CORE(shaderStorageImageWriteWithoutFormat), CORE(shaderClipDistance), CORE(shaderCullDistance),
    CORE(shaderInt16), CORE(dualSrcBlend), CORE(shaderImageGatherExtended),
    CORE(drawIndirectFirstInstance), CORE(fragmentStoresAndAtomics), CORE(tessellationShader),
    CORE(logicOp), CORE(vertexPipelineStoresAndAtomics),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        VkPhysicalDeviceVulkan12Features, NULL, samplerMirrorClampToEdge),
    TRANSFORM_FEEDBACK(transformFeedback), TRANSFORM_FEEDBACK(geometryStreams),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT,
        VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT,
        VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME, fragmentShaderPixelInterlock),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT,
        VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT,
        VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME, fragmentShaderSampleInterlock),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT,
        VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT,
        VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME, rasterizationOrderColorAttachmentAccess),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT,
        VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT,
        VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME, attachmentFeedbackLoopLayout),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT,
        VkPhysicalDeviceDepthClipEnableFeaturesEXT, VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME, depthClipEnable),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT,
        VkPhysicalDeviceExtendedDynamicStateFeaturesEXT, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME, extendedDynamicState),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES_EXT,
        VkPhysicalDeviceHostQueryResetFeaturesEXT, VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME, hostQueryReset),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES_EXT,
        VkPhysicalDeviceShaderDemoteToHelperInvocationFeaturesEXT,
        VK_EXT_SHADER_DEMOTE_TO_HELPER_INVOCATION_EXTENSION_NAME, shaderDemoteToHelperInvocation),
    ROBUST(robustBufferAccess2), ROBUST(robustImageAccess2), ROBUST(nullDescriptor),
    DIVISOR(vertexAttributeInstanceRateDivisor), DIVISOR(vertexAttributeInstanceRateZeroDivisor),
};

static const struct feature dxvk31_features[] = {
    CORE(shaderInt64), CORE(shaderSampledImageArrayDynamicIndexing),
    VK11(shaderDrawParameters), VK11(storageBuffer16BitAccess),
    VK12(bufferDeviceAddress), VK12(descriptorIndexing), VK12(storageBuffer8BitAccess),
    VK12(descriptorBindingSampledImageUpdateAfterBind), VK12(descriptorBindingUpdateUnusedWhilePending),
    VK12(descriptorBindingPartiallyBound), VK12(runtimeDescriptorArray), VK12(scalarBlockLayout),
    VK12(shaderInt8), VK12(timelineSemaphore), VK12(uniformBufferStandardLayout), VK12(vulkanMemoryModel),
    VK13(inlineUniformBlock), VK13(computeFullSubgroups), VK13(dynamicRendering), VK13(maintenance4),
    VK13(shaderZeroInitializeWorkgroupMemory), VK13(subgroupSizeControl), VK13(synchronization2),
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
        VkPhysicalDeviceMaintenance5FeaturesKHR, VK_KHR_MAINTENANCE_5_EXTENSION_NAME, maintenance5),
#ifdef VK_KHR_maintenance6
    EXT(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES_KHR,
        VkPhysicalDeviceMaintenance6FeaturesKHR, VK_KHR_MAINTENANCE_6_EXTENSION_NAME, maintenance6),
#endif
};

union feature_data {
    VkBaseOutStructure header;
    VkPhysicalDeviceDepthClipEnableFeaturesEXT depth_clip;
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT dynamic_state;
    VkPhysicalDeviceHostQueryResetFeaturesEXT query_reset;
    VkPhysicalDeviceShaderDemoteToHelperInvocationFeaturesEXT demote;
    VkPhysicalDeviceRobustness2FeaturesEXT robustness;
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT divisor;
    VkPhysicalDeviceVulkan11Features v11;
    VkPhysicalDeviceVulkan12Features v12;
    VkPhysicalDeviceVulkan13Features v13;
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5;
#ifdef VK_KHR_maintenance6
    VkPhysicalDeviceMaintenance6FeaturesKHR maintenance6;
#endif
    VkPhysicalDeviceTransformFeedbackFeaturesEXT transform_feedback;
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT fragment_interlock;
    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT rasterization_order;
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT feedback_loop;
};

static void check(VkResult result, const char *step)
{
    if (result == VK_SUCCESS)
        return;
    fprintf(stderr, "WINETONG_VK_FEATURE_ERROR %s result=%d\n", step, result);
    exit(1);
}

static VkResult create_device(VkPhysicalDevice physical, uint32_t family,
                              const char *extension, const VkPhysicalDeviceFeatures2 *enabled)
{
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = enabled, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
        .enabledExtensionCount = extension ? 1 : 0, .ppEnabledExtensionNames = extension ? &extension : NULL};
    VkDevice device;
    const VkResult result = vkCreateDevice(physical, &create, NULL, &device);
    if (result == VK_SUCCESS)
        vkDestroyDevice(device, NULL);
    return result;
}

static void probe_feature(VkPhysicalDevice physical, uint32_t family, const struct feature *feature,
                          int query_only)
{
    union feature_data reported_ext;
    memset(&reported_ext, 0, sizeof(reported_ext));
    reported_ext.header.sType = feature->type;
    VkPhysicalDeviceFeatures2 reported = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = feature->type ? &reported_ext : NULL};
    vkGetPhysicalDeviceFeatures2(physical, &reported);
    const void *from = feature->type ? (const void *)&reported_ext : (const void *)&reported;
    VkBool32 supported;
    memcpy(&supported, (const char *)from + feature->offset, sizeof(supported));
    if (!supported || query_only) {
        printf("WINETONG_VK_FEATURE %s advertised=%u\n", feature->name, supported != 0);
        return;
    }

    union feature_data enabled_ext;
    memset(&enabled_ext, 0, sizeof(enabled_ext));
    enabled_ext.header.sType = feature->type;
    VkPhysicalDeviceFeatures2 enabled = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = feature->type ? &enabled_ext : NULL};
    void *to = feature->type ? (void *)&enabled_ext : (void *)&enabled;
    memcpy((char *)to + feature->offset, &supported, sizeof(supported));
    if (feature->type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT)
        enabled.features.robustBufferAccess = reported.features.robustBufferAccess;
    printf("WINETONG_VK_FEATURE %s advertised=1 result=%d\n", feature->name,
        create_device(physical, family, feature->extension, &enabled));
}

static void probe_dxvk31_extensions(VkPhysicalDevice physical)
{
    const char *names[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, "VK_KHR_load_store_op_none",
        VK_EXT_LOAD_STORE_OP_NONE_EXTENSION_NAME, VK_KHR_MAINTENANCE_5_EXTENSION_NAME, "VK_KHR_maintenance6" };
    uint32_t count = 0;
    check(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL), "count-extensions");
    VkExtensionProperties *extensions = calloc(count ? count : 1, sizeof(*extensions));
    if (!extensions)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "allocate-extensions");
    check(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions), "list-extensions");
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        uint32_t version = 0;
        for (uint32_t j = 0; j < count; ++j) {
            if (!strcmp(names[i], extensions[j].extensionName)) {
                version = extensions[j].specVersion;
                break;
            }
        }
        printf("WINETONG_VK_EXTENSION %s version=%u\n", names[i], version);
    }
    free(extensions);
}

int main(int argc, char **argv)
{
    const int query_only = argc == 2 && !strcmp(argv[1], "--dxvk31");
    if (argc != 1 && !query_only)
        return 2;
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong feature checks", .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app};
    VkInstance instance;
    check(vkCreateInstance(&create, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumerate = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if (!count || (enumerate != VK_SUCCESS && enumerate != VK_INCOMPLETE))
        check(VK_ERROR_INITIALIZATION_FAILED, "physical-device");
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf("WINETONG_VK_FEATURE_DEVICE %s\n", properties.deviceName);
    printf("WINETONG_VK_FEATURE_LIMITS maxViewports=%u maxGeometryOutputVertices=%u\n",
        properties.limits.maxViewports, properties.limits.maxGeometryOutputVertices);
    if (query_only) {
        printf("WINETONG_VK_DXVK31_LIMITS apiVersion=%u.%u.%u maxPushConstantsSize=%u\n",
            VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion),
            VK_API_VERSION_PATCH(properties.apiVersion), properties.limits.maxPushConstantsSize);
        probe_dxvk31_extensions(physical);
        for (size_t i = 0; i < sizeof(dxvk31_features) / sizeof(dxvk31_features[0]); ++i)
            probe_feature(physical, 0, &dxvk31_features[i], 1);
        for (size_t i = 0; i < sizeof(features) / sizeof(features[0]); ++i)
            probe_feature(physical, 0, &features[i], 1);
        puts("WINETONG_VK_FEATURE_DONE");
        vkDestroyInstance(instance, NULL);
        return 0;
    }

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));
    if (!queues)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t family = 0;
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++family;
    free(queues);
    if (family == count)
        check(VK_ERROR_INITIALIZATION_FAILED, "graphics-queue");
    check(create_device(physical, family, NULL, NULL), "baseline-device");
    for (size_t i = 0; i < sizeof(features) / sizeof(features[0]); ++i)
        probe_feature(physical, family, &features[i], 0);
    puts("WINETONG_VK_FEATURE_DONE");
    vkDestroyInstance(instance, NULL);
    return 0;
}
