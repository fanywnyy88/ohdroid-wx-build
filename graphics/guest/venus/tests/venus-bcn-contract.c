/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>

static void require(bool condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "WINETONG_BCN_CONTRACT_ERROR %s\n", message);
        exit(1);
    }
}

struct image_case {
    VkImageType type;
    VkImageTiling tiling;
    VkImageCreateFlags flags;
    VkImageUsageFlags usage;
};

static const struct image_case cases[] = {
    { VK_IMAGE_TYPE_1D, VK_IMAGE_TILING_OPTIMAL, 0,
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT },
    { VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 0,
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT },
    { VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT },
    { VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, 0,
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT },
    { VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, 0,
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT },
    { VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 0, VK_IMAGE_USAGE_TRANSFER_SRC_BIT },
};

static bool format_properties_equal(VkFormatProperties a, VkFormatProperties b)
{
    return a.linearTilingFeatures == b.linearTilingFeatures &&
           a.optimalTilingFeatures == b.optimalTilingFeatures &&
           a.bufferFeatures == b.bufferFeatures;
}

static bool image_properties_equal(VkImageFormatProperties a, VkImageFormatProperties b)
{
    return a.maxExtent.width == b.maxExtent.width &&
           a.maxExtent.height == b.maxExtent.height &&
           a.maxExtent.depth == b.maxExtent.depth &&
           a.maxMipLevels == b.maxMipLevels &&
           a.maxArrayLayers == b.maxArrayLayers &&
           a.sampleCounts == b.sampleCounts &&
           a.maxResourceSize == b.maxResourceSize;
}

static bool valid_limits(struct image_case check, VkImageFormatProperties properties)
{
    const VkExtent3D extent = properties.maxExtent;
    if (!extent.width || !extent.height || !extent.depth || !properties.maxArrayLayers ||
        !properties.maxResourceSize || properties.sampleCounts != VK_SAMPLE_COUNT_1_BIT)
        return false;
    if (check.type == VK_IMAGE_TYPE_1D && (extent.height != 1 || extent.depth != 1))
        return false;
    if (check.type == VK_IMAGE_TYPE_2D && extent.depth != 1)
        return false;
    if (check.type == VK_IMAGE_TYPE_3D && properties.maxArrayLayers != 1)
        return false;
    uint32_t largest = extent.width > extent.height ? extent.width : extent.height;
    if (extent.depth > largest)
        largest = extent.depth;
    uint32_t expected_mips = 1;
    for (; largest > 1; largest >>= 1)
        ++expected_mips;
    return properties.maxMipLevels == expected_mips ||
           (check.tiling == VK_IMAGE_TILING_LINEAR && properties.maxMipLevels == 1);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong BCn contract", .apiVersion = VK_API_VERSION_1_3 };
    const char *const extensions[] = { VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME };
    const VkInstanceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app, .enabledExtensionCount = 1, .ppEnabledExtensionNames = extensions };
    VkInstance instance;
    require(vkCreateInstance(&create, NULL, &instance) == VK_SUCCESS, "create-instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult devices = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (devices == VK_SUCCESS || devices == VK_INCOMPLETE), "physical-device");
    const PFN_vkGetPhysicalDeviceFeatures2KHR feature_khr = (PFN_vkGetPhysicalDeviceFeatures2KHR)
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2KHR");
    const PFN_vkGetPhysicalDeviceFormatProperties2KHR format_khr = (PFN_vkGetPhysicalDeviceFormatProperties2KHR)
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFormatProperties2KHR");
    const PFN_vkGetPhysicalDeviceImageFormatProperties2KHR image_khr = (PFN_vkGetPhysicalDeviceImageFormatProperties2KHR)
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceImageFormatProperties2KHR");
    require(feature_khr && format_khr && image_khr, "KHR entry points");

    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    VkPhysicalDeviceFeatures features;
    VkPhysicalDeviceFeatures2 features_core = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    VkPhysicalDeviceFeatures2 features_alias = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    vkGetPhysicalDeviceFeatures(physical, &features);
    vkGetPhysicalDeviceFeatures2(physical, &features_core);
    feature_khr(physical, &features_alias);
    const VkBool32 bc = features.textureCompressionBC;
    printf("WINETONG_BCN_CONTRACT_DEVICE gpu=%s bc=%u core=%u khr=%u maxViewports=%u\n",
        properties.deviceName, bc, features_core.features.textureCompressionBC,
        features_alias.features.textureCompressionBC, properties.limits.maxViewports);
    unsigned int failures = (bc != features_core.features.textureCompressionBC ||
                             bc != features_alias.features.textureCompressionBC);
    unsigned int raw_mismatches = 0;
    const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

    for (VkFormat format = VK_FORMAT_BC1_RGB_UNORM_BLOCK; format <= VK_FORMAT_BC7_SRGB_BLOCK; ++format) {
        VkFormatProperties format_legacy;
        VkFormatProperties3 format_large = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
        VkFormatProperties3 format_large_alias = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
        VkFormatProperties2 format_core = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &format_large };
        VkFormatProperties2 format_alias = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &format_large_alias };
        vkGetPhysicalDeviceFormatProperties(physical, format, &format_legacy);
        vkGetPhysicalDeviceFormatProperties2(physical, format, &format_core);
        format_khr(physical, format, &format_alias);
        const VkFormatFeatureFlags optimal = format_legacy.optimalTilingFeatures;
        if (!format_properties_equal(format_legacy, format_core.formatProperties) ||
            !format_properties_equal(format_legacy, format_alias.formatProperties) ||
            format_large.optimalTilingFeatures != format_large_alias.optimalTilingFeatures ||
            (bc && ((optimal & required) != required ||
                    (format_large.optimalTilingFeatures & required) != required))) {
            ++failures;
            printf("WINETONG_BCN_CONTRACT_FAIL format=%d check=format-features\n", format);
        }

        unsigned int supported = 0;
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const struct image_case check = cases[i];
            const VkPhysicalDeviceImageFormatInfo2 query = {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .format = format,
                .type = check.type, .tiling = check.tiling, .usage = check.usage, .flags = check.flags };
            VkImageFormatProperties legacy = { 0 };
            VkImageFormatProperties2 core = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
            VkImageFormatProperties2 alias = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
            const VkResult result = vkGetPhysicalDeviceImageFormatProperties(physical,
                format, check.type, check.tiling, check.usage, check.flags, &legacy);
            const VkResult result_core = vkGetPhysicalDeviceImageFormatProperties2(physical, &query, &core);
            const VkResult result_alias = image_khr(physical, &query, &alias);
            if (result == VK_SUCCESS)
                supported |= 1u << i;
            if (result != result_core || result != result_alias ||
                (result == VK_SUCCESS && (!valid_limits(check, legacy) ||
                    !image_properties_equal(legacy, core.imageFormatProperties) ||
                    !image_properties_equal(legacy, alias.imageFormatProperties)))) {
                ++failures;
                printf("WINETONG_BCN_CONTRACT_FAIL format=%d case=%zu results=%d,%d,%d extent=%u,%u,%u mips=%u layers=%u\n",
                    format, i, result, result_core, result_alias, legacy.maxExtent.width, legacy.maxExtent.height,
                    legacy.maxExtent.depth, legacy.maxMipLevels, legacy.maxArrayLayers);
            }
            if (check.usage == VK_IMAGE_USAGE_TRANSFER_SRC_BIT && result == VK_SUCCESS &&
                !(optimal & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT))
                ++raw_mismatches;
        }
        printf("WINETONG_BCN_CONTRACT_FORMAT format=%d optimal=%x image_cases=%02x\n", format, optimal, supported);
    }

    printf("WINETONG_BCN_CONTRACT_RESULT formats=16 failures=%u raw_query_mismatches=%u\n", failures, raw_mismatches);
    vkDestroyInstance(instance, NULL);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
