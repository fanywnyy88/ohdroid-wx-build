/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Vulkan device-creation probe for the WineTong graphics stack.
 *
 * DXVK logs its device properties and queue families and then fails with a
 * generic "Failed to create D3D11 device". This program reproduces the
 * vkCreateDevice step without DXVK: it creates the same instance extensions,
 * enumerates the Venus physical device, and tries vkCreateDevice with the
 * extension set DXVK enables, one extension at a time and all together. The
 * VkResult of each attempt identifies which extension or feature combination
 * the guest Vulkan stack rejects.
 *
 * Usage (Wine command line or double-click):
 *   gpu-vulkan-probe-x86_64.exe
 *
 * Output: gpu-vulkan-probe.log next to the executable, and the same lines on
 * stdout. The final line is "done failures=N".
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static FILE *output;

static void report(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stdout, format, args);
    va_end(args);
    fputc('\n', stdout);
    fflush(stdout);
    if (output) {
        va_start(args, format);
        vfprintf(output, format, args);
        va_end(args);
        fputc('\n', output);
        fflush(output);
    }
}

static const char *result_name(VkResult result)
{
    switch (result) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_EVENT_SET: return "VK_EVENT_SET";
    case VK_EVENT_RESET: return "VK_EVENT_RESET";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_INCOMPATIBLE_DISPLAY_KHR: return "VK_ERROR_INCOMPATIBLE_DISPLAY_KHR";
    case VK_ERROR_VALIDATION_FAILED_EXT: return "VK_ERROR_VALIDATION_FAILED_EXT";
    case VK_ERROR_INVALID_SHADER_NV: return "VK_ERROR_INVALID_SHADER_NV";
    default: return "VK_ERROR_UNKNOWN";
    }
}

static bool open_output(void)
{
    char module[MAX_PATH];
    const DWORD length = GetModuleFileNameA(NULL, module, ARRAY_SIZE(module));
    if (!length || length >= ARRAY_SIZE(module))
        return false;
    char *slash = strrchr(module, '\\');
    if (!slash)
        return false;
    slash[1] = '\0';
    char path[MAX_PATH];
    if (snprintf(path, sizeof(path), "%sgpu-vulkan-probe.log", module) >= (int)sizeof(path))
        return false;
    output = fopen(path, "wb");
    return output != NULL;
}

struct ext_case {
    const char *label;
    const char *names[4];
};

static const struct ext_case ext_cases[] = {
    {"depth-clip-enable", {"VK_EXT_depth_clip_enable"}},
    {"hdr-metadata", {"VK_KHR_swapchain", "VK_EXT_hdr_metadata"}},
    {"line-rasterization", {"VK_EXT_line_rasterization"}},
    {"robustness2", {"VK_EXT_robustness2"}},
    {"swapchain-maintenance1", {"VK_KHR_swapchain", "VK_EXT_swapchain_maintenance1"}},
    {"transform-feedback", {"VK_EXT_transform_feedback"}},
    {"vertex-attribute-divisor", {"VK_EXT_vertex_attribute_divisor"}},
    {"external-memory-win32", {"VK_KHR_external_memory_win32"}},
    {"external-semaphore-win32", {"VK_KHR_external_semaphore_win32"}},
    {"maintenance5", {"VK_KHR_maintenance5"}},
    {"present-id", {"VK_KHR_swapchain", "VK_KHR_present_id"}},
    {"present-wait", {"VK_KHR_swapchain", "VK_KHR_present_id", "VK_KHR_present_wait"}},
    {"swapchain-mutable-format", {"VK_KHR_swapchain", "VK_KHR_swapchain_mutable_format"}},
    {"win32-keyed-mutex", {"VK_KHR_win32_keyed_mutex"}},
};

static const char *const all_extensions[] = {
    "VK_EXT_depth_clip_enable",
    "VK_EXT_hdr_metadata",
    "VK_EXT_line_rasterization",
    "VK_EXT_robustness2",
    "VK_EXT_swapchain_maintenance1",
    "VK_EXT_transform_feedback",
    "VK_EXT_vertex_attribute_divisor",
    "VK_KHR_external_memory_win32",
    "VK_KHR_external_semaphore_win32",
    "VK_KHR_maintenance5",
    "VK_KHR_present_id",
    "VK_KHR_present_wait",
    "VK_KHR_swapchain",
    "VK_KHR_swapchain_mutable_format",
    "VK_KHR_win32_keyed_mutex",
};

static bool has_extension(const VkExtensionProperties *properties, uint32_t count,
    const char *name)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (!strcmp(properties[i].extensionName, name))
            return true;
    }
    return false;
}

static VkResult try_device(PFN_vkCreateDevice create, PFN_vkDestroyDevice destroy,
    VkPhysicalDevice physical_device, uint32_t queue_family,
    const char *const *extensions, uint32_t extension_count, const void *feature_chain)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = queue_family,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = feature_chain,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = extension_count,
        .ppEnabledExtensionNames = extensions,
    };
    VkDevice device = VK_NULL_HANDLE;
    const VkResult result = create(physical_device, &device_info, NULL, &device);
    if (result == VK_SUCCESS)
        destroy(device, NULL);
    return result;
}

int main(void)
{
    int failures = 0;
    open_output();
    report("gpu-vulkan-probe: start");

    const HMODULE loader = LoadLibraryA("vulkan-1.dll");
    if (!loader) {
        report("load vulkan-1.dll: failed (%lu)", GetLastError());
        return 2;
    }
    const PFN_vkGetInstanceProcAddr get_instance_proc_addr =
        (PFN_vkGetInstanceProcAddr)GetProcAddress(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc_addr) {
        report("vkGetInstanceProcAddr: missing");
        return 2;
    }
    const PFN_vkCreateInstance create_instance =
        (PFN_vkCreateInstance)get_instance_proc_addr(NULL, "vkCreateInstance");
    const PFN_vkEnumerateInstanceExtensionProperties enumerate_instance_extensions =
        (PFN_vkEnumerateInstanceExtensionProperties)get_instance_proc_addr(NULL,
            "vkEnumerateInstanceExtensionProperties");
    if (!create_instance || !enumerate_instance_extensions) {
        report("global Vulkan commands: missing");
        return 2;
    }

    uint32_t instance_extension_count = 0;
    if (enumerate_instance_extensions(NULL, &instance_extension_count, NULL) != VK_SUCCESS) {
        report("enumerate instance extensions: failed");
        return 2;
    }
    VkExtensionProperties *instance_extensions =
        calloc(instance_extension_count, sizeof(*instance_extensions));
    if (instance_extensions)
        enumerate_instance_extensions(NULL, &instance_extension_count, instance_extensions);

    static const char *const wanted_instance_extensions[] = {
        "VK_KHR_surface",
        "VK_KHR_win32_surface",
        "VK_EXT_surface_maintenance1",
        "VK_KHR_get_surface_capabilities2",
    };
    const char *enable_instance_extensions[ARRAY_SIZE(wanted_instance_extensions)];
    uint32_t enable_instance_count = 0;
    for (uint32_t i = 0; i < ARRAY_SIZE(wanted_instance_extensions); ++i) {
        const bool present = instance_extensions &&
            has_extension(instance_extensions, instance_extension_count,
                wanted_instance_extensions[i]);
        report("instance extension %s: %s", wanted_instance_extensions[i],
            present ? "present" : "missing");
        if (present)
            enable_instance_extensions[enable_instance_count++] = wanted_instance_extensions[i];
    }
    free(instance_extensions);

    const VkApplicationInfo application = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "gpu-vulkan-probe",
        .applicationVersion = 1,
        .pEngineName = "none",
        .engineVersion = 1,
        .apiVersion = VK_API_VERSION_1_3,
    };
    VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &application,
        .enabledExtensionCount = enable_instance_count,
        .ppEnabledExtensionNames = enable_instance_extensions,
    };
    VkInstance instance = VK_NULL_HANDLE;
    VkResult result = create_instance(&instance_info, NULL, &instance);
    report("vkCreateInstance with %u extensions: %s", enable_instance_count,
        result_name(result));
    if (result != VK_SUCCESS) {
        failures++;
        instance_info.enabledExtensionCount = 0;
        instance_info.ppEnabledExtensionNames = NULL;
        result = create_instance(&instance_info, NULL, &instance);
        report("vkCreateInstance without extensions: %s", result_name(result));
        if (result != VK_SUCCESS)
            goto done;
    }

#define LOAD_INSTANCE(variable, name) \
    const PFN_##name variable = (PFN_##name)get_instance_proc_addr(instance, #name)
    LOAD_INSTANCE(enumerate_physical_devices, vkEnumeratePhysicalDevices);
    LOAD_INSTANCE(get_physical_device_properties, vkGetPhysicalDeviceProperties);
    LOAD_INSTANCE(get_physical_device_queue_family_properties,
        vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD_INSTANCE(enumerate_device_extension_properties, vkEnumerateDeviceExtensionProperties);
    LOAD_INSTANCE(create_device, vkCreateDevice);
    LOAD_INSTANCE(destroy_device, vkDestroyDevice);
    LOAD_INSTANCE(get_physical_device_features2, vkGetPhysicalDeviceFeatures2);
    LOAD_INSTANCE(destroy_instance, vkDestroyInstance);
    if (!enumerate_physical_devices || !get_physical_device_properties ||
        !get_physical_device_queue_family_properties || !enumerate_device_extension_properties ||
        !create_device || !destroy_device || !get_physical_device_features2 ||
        !destroy_instance) {
        report("instance Vulkan commands: missing");
        failures++;
        goto destroy_instance;
    }

    uint32_t device_count = 0;
    result = enumerate_physical_devices(instance, &device_count, NULL);
    report("vkEnumeratePhysicalDevices: %s, count=%u", result_name(result), device_count);
    if (result != VK_SUCCESS || !device_count) {
        failures++;
        goto destroy_instance;
    }
    VkPhysicalDevice *devices = calloc(device_count, sizeof(*devices));
    if (!devices) {
        failures++;
        goto destroy_instance;
    }
    result = enumerate_physical_devices(instance, &device_count, devices);
    if (result != VK_SUCCESS) {
        report("vkEnumeratePhysicalDevices second call: %s", result_name(result));
        failures++;
        free(devices);
        goto destroy_instance;
    }

    for (uint32_t device_index = 0; device_index < device_count; ++device_index) {
        VkPhysicalDeviceProperties properties;
        get_physical_device_properties(devices[device_index], &properties);
        report("device[%u]: %s api=%u.%u.%u driver=%u.%u.%u vendor=0x%04x device=0x%04x",
            device_index, properties.deviceName,
            VK_API_VERSION_MAJOR(properties.apiVersion),
            VK_API_VERSION_MINOR(properties.apiVersion),
            VK_API_VERSION_PATCH(properties.apiVersion),
            VK_API_VERSION_MAJOR(properties.driverVersion),
            VK_API_VERSION_MINOR(properties.driverVersion),
            VK_API_VERSION_PATCH(properties.driverVersion),
            properties.vendorID, properties.deviceID);

        uint32_t queue_count = 0;
        get_physical_device_queue_family_properties(devices[device_index], &queue_count, NULL);
        VkQueueFamilyProperties *queues = calloc(queue_count ? queue_count : 1, sizeof(*queues));
        if (!queues) {
            failures++;
            continue;
        }
        get_physical_device_queue_family_properties(devices[device_index], &queue_count, queues);
        uint32_t graphics_family = UINT32_MAX;
        for (uint32_t i = 0; i < queue_count; ++i) {
            report("device[%u] queue[%u]: flags=0x%x queues=%u",
                device_index, i, queues[i].queueFlags, queues[i].queueCount);
            if (graphics_family == UINT32_MAX && (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                graphics_family = i;
        }
        free(queues);
        if (graphics_family == UINT32_MAX) {
            report("device[%u]: no graphics queue", device_index);
            failures++;
            continue;
        }

        uint32_t extension_count = 0;
        enumerate_device_extension_properties(devices[device_index], NULL, &extension_count, NULL);
        VkExtensionProperties *extensions = calloc(extension_count ? extension_count : 1,
            sizeof(*extensions));
        if (!extensions) {
            failures++;
            continue;
        }
        enumerate_device_extension_properties(devices[device_index], NULL, &extension_count,
            extensions);
        for (uint32_t i = 0; i < ARRAY_SIZE(all_extensions); ++i) {
            report("device[%u] extension %s: %s", device_index, all_extensions[i],
                has_extension(extensions, extension_count, all_extensions[i]) ?
                    "present" : "missing");
        }

        const uint32_t all_extension_count = ARRAY_SIZE(all_extensions);
        result = try_device(create_device, destroy_device, devices[device_index],
            graphics_family, NULL, 0, NULL);
        report("device[%u] vkCreateDevice baseline: %s", device_index, result_name(result));
        if (result != VK_SUCCESS)
            failures++;

        for (uint32_t i = 0; i < ARRAY_SIZE(ext_cases); ++i) {
            uint32_t count = 0;
            while (count < ARRAY_SIZE(ext_cases[i].names) && ext_cases[i].names[count])
                count++;
            result = try_device(create_device, destroy_device, devices[device_index],
                graphics_family, ext_cases[i].names, count, NULL);
            report("device[%u] vkCreateDevice %s: %s", device_index, ext_cases[i].label,
                result_name(result));
            if (result != VK_SUCCESS)
                failures++;
        }

        result = try_device(create_device, destroy_device, devices[device_index],
            graphics_family, all_extensions, all_extension_count, NULL);
        report("device[%u] vkCreateDevice all-extensions: %s", device_index,
            result_name(result));
        if (result != VK_SUCCESS)
            failures++;

        /* Query and enable the same feature structs DXVK puts in the pNext
           chain. DXVK's catch block hides the Vulkan result, so reproducing
           the chain here is what identifies the rejected feature. */
        VkPhysicalDeviceFeatures2 features = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        VkPhysicalDeviceVulkan11Features features11 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
        VkPhysicalDeviceVulkan12Features features12 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceVulkan13Features features13 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceRobustness2FeaturesEXT robustness2 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
        VkPhysicalDeviceTransformFeedbackFeaturesEXT transform_feedback = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
        VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT vertex_divisor = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
        VkPhysicalDeviceDepthClipEnableFeaturesEXT depth_clip = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT};
        VkPhysicalDeviceLineRasterizationFeaturesEXT line_rasterization = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT swapchain_maintenance1 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        VkPhysicalDevicePresentIdFeaturesKHR present_id = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
        VkPhysicalDevicePresentWaitFeaturesKHR present_wait = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
        VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR};
        features.pNext = &features11;
        features11.pNext = &features12;
        features12.pNext = &features13;
        features13.pNext = &robustness2;
        robustness2.pNext = &transform_feedback;
        transform_feedback.pNext = &vertex_divisor;
        vertex_divisor.pNext = &depth_clip;
        depth_clip.pNext = &line_rasterization;
        line_rasterization.pNext = &swapchain_maintenance1;
        swapchain_maintenance1.pNext = &present_id;
        present_id.pNext = &present_wait;
        present_wait.pNext = &maintenance5;
        maintenance5.pNext = NULL;
        get_physical_device_features2(devices[device_index], &features);

#define RESET_FEATURE_CHAIN() do { \
    features.pNext = &features11; \
    features11.pNext = &features12; \
    features12.pNext = &features13; \
    features13.pNext = NULL; \
} while (0)
#define ATTEMPT_FEATURE(label, tail) do { \
    RESET_FEATURE_CHAIN(); \
    features13.pNext = (tail); \
    (tail)->pNext = NULL; \
    result = try_device(create_device, destroy_device, devices[device_index], \
        graphics_family, all_extensions, all_extension_count, &features); \
    report("device[%u] vkCreateDevice features-%s: %s", device_index, label, \
        result_name(result)); \
    if (result != VK_SUCCESS) failures++; \
} while (0)

        ATTEMPT_FEATURE("robustness2", &robustness2);
        ATTEMPT_FEATURE("transform-feedback", &transform_feedback);
        ATTEMPT_FEATURE("vertex-attribute-divisor", &vertex_divisor);

        /* DXVK forces both transform feedback features on, regardless of the
           queried support. Reproduce that request to see whether this device
           rejects it. */
        report("device[%u] queried transformFeedback=%u geometryStreams=%u", device_index,
            transform_feedback.transformFeedback, transform_feedback.geometryStreams);
        VkPhysicalDeviceTransformFeedbackFeaturesEXT forced_xfb = transform_feedback;
        forced_xfb.transformFeedback = VK_TRUE;
        forced_xfb.geometryStreams = VK_TRUE;
        RESET_FEATURE_CHAIN();
        features13.pNext = &forced_xfb;
        forced_xfb.pNext = NULL;
        result = try_device(create_device, destroy_device, devices[device_index],
            graphics_family, all_extensions, all_extension_count, &features);
        report("device[%u] vkCreateDevice features-transform-feedback-forced: %s",
            device_index, result_name(result));
        if (result != VK_SUCCESS)
            failures++;
        {
            static const char *const xfb_extension[] = {"VK_EXT_transform_feedback"};
            RESET_FEATURE_CHAIN();
            features13.pNext = &forced_xfb;
            forced_xfb.pNext = NULL;
            result = try_device(create_device, destroy_device, devices[device_index],
                graphics_family, xfb_extension, ARRAY_SIZE(xfb_extension), &features);
            report("device[%u] vkCreateDevice features-transform-feedback-forced-min: %s",
                device_index, result_name(result));
            if (result != VK_SUCCESS)
                failures++;
        }
        ATTEMPT_FEATURE("depth-clip-enable", &depth_clip);
        ATTEMPT_FEATURE("line-rasterization", &line_rasterization);
        ATTEMPT_FEATURE("swapchain-maintenance1", &swapchain_maintenance1);
        ATTEMPT_FEATURE("present-id", &present_id);
        ATTEMPT_FEATURE("present-wait", &present_wait);
        ATTEMPT_FEATURE("maintenance5", &maintenance5);

        RESET_FEATURE_CHAIN();
        features13.pNext = &robustness2;
        robustness2.pNext = &transform_feedback;
        transform_feedback.pNext = &vertex_divisor;
        vertex_divisor.pNext = &depth_clip;
        depth_clip.pNext = &line_rasterization;
        line_rasterization.pNext = &swapchain_maintenance1;
        swapchain_maintenance1.pNext = &present_id;
        present_id.pNext = &present_wait;
        present_wait.pNext = &maintenance5;
        maintenance5.pNext = NULL;
        result = try_device(create_device, destroy_device, devices[device_index],
            graphics_family, all_extensions, all_extension_count, &features);
        report("device[%u] vkCreateDevice features-all: %s", device_index,
            result_name(result));
        if (result != VK_SUCCESS)
            failures++;

#undef ATTEMPT_FEATURE
#undef RESET_FEATURE_CHAIN

        free(extensions);
    }
    free(devices);

destroy_instance:
    destroy_instance(instance, NULL);
done:
    report("done failures=%d", failures);
    if (output)
        fclose(output);
    return failures ? 1 : 0;
}
