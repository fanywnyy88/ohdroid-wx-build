/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>
#include <stdio.h>

static void report(const char *function, VkFormat format, VkResult result,
                   const VkImageFormatProperties *properties)
{
    printf("WINETONG_VK_FORMAT bits=%zu api=%s format=%d result=%d "
           "extent=%ux%ux%u mips=%u layers=%u samples=%u\n",
           8 * sizeof(void *), function, format, result, properties->maxExtent.width,
           properties->maxExtent.height, properties->maxExtent.depth, properties->maxMipLevels,
           properties->maxArrayLayers, properties->sampleCounts);
}

int main(void)
{
    static const VkFormat formats[] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_BC1_RGBA_UNORM_BLOCK };
    const char *extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong format probe", .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo create_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app, .enabledExtensionCount = 1, .ppEnabledExtensionNames = &extension };
    VkInstance instance;
    VkPhysicalDevice device;
    uint32_t count = 1;

    setvbuf(stdout, NULL, _IONBF, 0);
    HMODULE module = LoadLibraryA("vulkan-1.dll");
    if (!module) return 1;
    PFN_vkGetInstanceProcAddr get_proc = (PFN_vkGetInstanceProcAddr)(void *)
        GetProcAddress(module, "vkGetInstanceProcAddr");
    if (!get_proc) return 1;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance");
    if (!create || create(&create_info, NULL, &instance) != VK_SUCCESS) return 1;

    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)get_proc(instance, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)
        get_proc(instance, "vkEnumeratePhysicalDevices");
    VkResult result = enumerate(instance, &count, &device);
    if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count != 1) {
        destroy(instance, NULL);
        return 1;
    }
    PFN_vkGetPhysicalDeviceFeatures features = (PFN_vkGetPhysicalDeviceFeatures)
        get_proc(instance, "vkGetPhysicalDeviceFeatures");
    VkPhysicalDeviceFeatures supported;
    features(device, &supported);
    printf("WINETONG_VK_FORMAT_FEATURES bits=%zu bc=%u multi_viewport=%u\n",
           8 * sizeof(void *), supported.textureCompressionBC, supported.multiViewport);

    PFN_vkGetPhysicalDeviceImageFormatProperties legacy = (PFN_vkGetPhysicalDeviceImageFormatProperties)
        get_proc(instance, "vkGetPhysicalDeviceImageFormatProperties");
    PFN_vkGetPhysicalDeviceImageFormatProperties2 core = (PFN_vkGetPhysicalDeviceImageFormatProperties2)
        get_proc(instance, "vkGetPhysicalDeviceImageFormatProperties2");
    PFN_vkGetPhysicalDeviceImageFormatProperties2KHR khr = (PFN_vkGetPhysicalDeviceImageFormatProperties2KHR)
        get_proc(instance, "vkGetPhysicalDeviceImageFormatProperties2KHR");

    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        VkPhysicalDeviceImageFormatInfo2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
            .format = formats[i], .type = VK_IMAGE_TYPE_2D, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT };
        VkImageFormatProperties properties = { 0 };
        result = legacy(device, query.format, query.type, query.tiling, query.usage, query.flags, &properties);
        report("legacy", query.format, result, &properties);
        VkImageFormatProperties2 properties2 = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
        if (core) {
            result = core(device, &query, &properties2);
            report("core", query.format, result, &properties2.imageFormatProperties);
        }
        properties2.imageFormatProperties = (VkImageFormatProperties){ 0 };
        if (khr) {
            result = khr(device, &query, &properties2);
            report("khr", query.format, result, &properties2.imageFormatProperties);
        }
    }
    destroy(instance, NULL);
    FreeLibrary(module);
    return 0;
}
