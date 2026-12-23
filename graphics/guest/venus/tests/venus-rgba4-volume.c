/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
#include <vulkan/vulkan.h>

static void probe(VkPhysicalDevice device, VkFormat format, VkImageType type, VkImageTiling tiling,
                  VkImageUsageFlags usage)
{
    VkImageFormatProperties properties = {0};
    VkResult result = vkGetPhysicalDeviceImageFormatProperties(device, format, type, tiling, usage, 0, &properties);
    printf("WINETONG_RGBA4 format=%d type=%d tiling=%d usage=%x result=%d depth=%u mips=%u\n",
           format, type, tiling, usage, result, properties.maxExtent.depth, properties.maxMipLevels);
}

int main(void)
{
    const VkApplicationInfo api = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &api};
    VkInstance instance;
    if (vkCreateInstance(&create, NULL, &instance) != VK_SUCCESS)
        return 1;
    unsigned count = 1;
    VkPhysicalDevice device;
    const VkResult result = vkEnumeratePhysicalDevices(instance, &count, &device);
    if (!count || (result != VK_SUCCESS && result != VK_INCOMPLETE))
        return 2;
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(device, &properties);
    const VkFormat formats[] = {VK_FORMAT_A4R4G4B4_UNORM_PACK16, VK_FORMAT_B4G4R4A4_UNORM_PACK16,
        VK_FORMAT_R4G4B4A4_UNORM_PACK16, VK_FORMAT_R8G8B8A8_UNORM};
    const VkImageUsageFlags sampled = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkPhysicalDevice4444FormatsFeaturesEXT fmt = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_4444_FORMATS_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &fmt};
    vkGetPhysicalDeviceFeatures2(device, &features);
    printf("WINETONG_RGBA4 gpu=%s formatA4R4G4B4=%u\n", properties.deviceName, fmt.formatA4R4G4B4);
    for (unsigned i = 0; i < sizeof(formats)/sizeof(formats[0]); ++i) {
        probe(device, formats[i], VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, sampled);
        probe(device, formats[i], VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, sampled);
        probe(device, formats[i], VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_LINEAR, sampled);
        probe(device, formats[i], VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
              sampled | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    }
    vkDestroyInstance(instance, NULL);
    return 0;
}
