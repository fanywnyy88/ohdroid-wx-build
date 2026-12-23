/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static const struct { VkFormat value; const char *name; } formats[] = {
#include "disjoint-formats.inc"
};

int main(void)
{
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong Vulkan format query", .apiVersion = VK_API_VERSION_1_2 };
    const VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    VkResult result = vkCreateInstance(&ci, NULL, &instance);
    printf("VK_FORMAT_QUERY_INSTANCE result=%d\n", result);
    if (result != VK_SUCCESS)
        return 1;
    uint32_t count = 1;
    VkPhysicalDevice device;
    result = vkEnumeratePhysicalDevices(instance, &count, &device);
    printf("VK_FORMAT_QUERY_DEVICES result=%d count=%u\n", result, count);
    if (!count || (result != VK_SUCCESS && result != VK_INCOMPLETE))
        return 1;
    VkPhysicalDeviceProperties device_props;
    vkGetPhysicalDeviceProperties(device, &device_props);
    uint32_t extension_count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, NULL, &extension_count, NULL) != VK_SUCCESS)
        return 1;
    VkExtensionProperties *ext = calloc(extension_count ? extension_count : 1, sizeof(*ext));
    if (!ext || vkEnumerateDeviceExtensionProperties(device, NULL, &extension_count, ext) != VK_SUCCESS)
        return 1;
    bool drm = false, maintenance6 = false;
    for (uint32_t i = 0; i < extension_count; ++i) {
        drm |= !strcmp(ext[i].extensionName, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
        maintenance6 |= !strcmp(ext[i].extensionName, VK_KHR_MAINTENANCE_6_EXTENSION_NAME);
    }
    free(ext);
    printf("VK_FORMAT_QUERY_DEVICE name=%s api=%u.%u.%u drm=%d maintenance6=%d\n",
           device_props.deviceName, VK_API_VERSION_MAJOR(device_props.apiVersion),
           VK_API_VERSION_MINOR(device_props.apiVersion), VK_API_VERSION_PATCH(device_props.apiVersion),
           drm, maintenance6);
    unsigned matches = 0;
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        VkDrmFormatModifierPropertiesListEXT modifiers = {
            .sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT };
        VkFormatProperties2 props = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
            .pNext = drm ? &modifiers : NULL };
        vkGetPhysicalDeviceFormatProperties2(device, formats[i].value, &props);
        const bool linear = props.formatProperties.linearTilingFeatures & VK_FORMAT_FEATURE_DISJOINT_BIT;
        const bool optimal = props.formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_DISJOINT_BIT;
        unsigned drm_disjoint = 0;
        if (modifiers.drmFormatModifierCount) {
            modifiers.pDrmFormatModifierProperties =
                calloc(modifiers.drmFormatModifierCount, sizeof(*modifiers.pDrmFormatModifierProperties));
            if (!modifiers.pDrmFormatModifierProperties)
                return 1;
            vkGetPhysicalDeviceFormatProperties2(device, formats[i].value, &props);
            for (uint32_t m = 0; m < modifiers.drmFormatModifierCount; ++m)
                drm_disjoint += (modifiers.pDrmFormatModifierProperties[m].drmFormatModifierTilingFeatures &
                                 VK_FORMAT_FEATURE_DISJOINT_BIT) != 0;
            free(modifiers.pDrmFormatModifierProperties);
        }
        if (linear || optimal || drm_disjoint) {
            ++matches;
            printf("VK_FORMAT_DISJOINT name=%s linear=%d optimal=%d drm=%u\n",
                   formats[i].name, linear, optimal, drm_disjoint);
        }
    }
    printf("VK_FORMAT_QUERY_DONE checked=%zu disjoint=%u\n",
           sizeof(formats) / sizeof(formats[0]), matches);
    vkDestroyInstance(instance, NULL);
    return 0;
}
