/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static void require(int condition, const char *step)
{
    if (condition)
        return;
    fprintf(stderr, VULKAN_TEST_TAG " step=%s\n", step);
    exit(1);
}

static void check(VkResult result, const char *step)
{
    if (result == VK_SUCCESS)
        return;
    fprintf(stderr, VULKAN_TEST_TAG " step=%s result=%d\n", step, result);
    exit(1);
}

struct buffer {
    VkBuffer handle;
    VkDeviceMemory memory;
    void *data;
};

static struct buffer create_buffer_from_info(VkPhysicalDevice physical, VkDevice device,
                                             const VkBufferCreateInfo *create, VkMemoryAllocateFlags allocate_flags)
{
    struct buffer buffer;
    check(vkCreateBuffer(device, create, NULL, &buffer.handle), "buffer");
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t index = 0;
    for (; index < memory.memoryTypeCount; ++index)
        if ((requirements.memoryTypeBits & (1u << index)) &&
            (memory.memoryTypes[index].propertyFlags & flags) == flags)
            break;
    require(index < memory.memoryTypeCount, "host-coherent-buffer-memory");
    const VkMemoryAllocateFlagsInfo flags_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = allocate_flags,
    };
    const VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = allocate_flags ? &flags_info : NULL, .allocationSize = requirements.size, .memoryTypeIndex = index };
    check(vkAllocateMemory(device, &alloc, NULL, &buffer.memory), "allocate");
    check(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0), "bind-buffer");
    check(vkMapMemory(device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.data), "map");
    return buffer;
}

static inline struct buffer create_buffer_with_flags(VkPhysicalDevice physical, VkDevice device, VkDeviceSize size,
                                                      VkBufferUsageFlags usage, VkMemoryAllocateFlags allocate_flags)
{
    const VkBufferCreateInfo create = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size, .usage = usage };
    return create_buffer_from_info(physical, device, &create, allocate_flags);
}

static inline struct buffer create_buffer(VkPhysicalDevice physical, VkDevice device, VkDeviceSize size,
                                           VkBufferUsageFlags usage)
{
    return create_buffer_with_flags(physical, device, size, usage, 0);
}

static inline VkShaderModuleCreateInfo read_shader_code(const char *path)
{
    FILE *file = fopen(path, "rb");
    require(file && fseek(file, 0, SEEK_END) == 0, "open-shader");
    const long length = ftell(file);
    require(length > 0 && length % 4 == 0 && fseek(file, 0, SEEK_SET) == 0, "shader-size");
    uint32_t *code = malloc(length);
    require(code && fread(code, 1, length, file) == (size_t)length, "read-shader");
    fclose(file);
    return (VkShaderModuleCreateInfo) { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = length, .pCode = code };
}

static inline VkShaderModule load_shader(VkDevice device, const char *path)
{
    const VkShaderModuleCreateInfo info = read_shader_code(path);
    VkShaderModule shader;
    check(vkCreateShaderModule(device, &info, NULL, &shader), "shader-module");
    free((void *)info.pCode);
    return shader;
}

struct target {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
};

static inline VkDeviceMemory bind_image(VkPhysicalDevice physical, VkDevice device, VkImage image)
{
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, image, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    uint32_t index = 0;
    for (; index < memory.memoryTypeCount; ++index)
        if ((requirements.memoryTypeBits & (1u << index)) &&
            (memory.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            break;
    require(index < memory.memoryTypeCount, "device-local-image-memory");
    const VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = index };
    VkDeviceMemory storage;
    check(vkAllocateMemory(device, &alloc, NULL, &storage), "allocate-image");
    check(vkBindImageMemory(device, image, storage, 0), "bind-image");
    return storage;
}

static inline struct target create_attachment_samples(VkPhysicalDevice physical, VkDevice device,
                                                      VkFormat format, VkExtent3D extent,
                                                      VkImageUsageFlags usage, VkImageAspectFlags aspect,
                                                      VkSampleCountFlagBits samples)
{
    struct target target;
    const VkImageCreateInfo create = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = extent,
        .mipLevels = 1, .arrayLayers = 1, .samples = samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    check(vkCreateImage(device, &create, NULL, &target.image), "make-image");
    target.memory = bind_image(physical, device, target.image);
    const VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = target.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = { aspect, 0, 1, 0, 1 } };
    check(vkCreateImageView(device, &view, NULL, &target.view), "image-view");
    return target;
}

static inline struct target create_attachment(VkPhysicalDevice physical, VkDevice device,
                                              VkFormat format, VkExtent3D extent,
                                              VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    return create_attachment_samples(physical, device, format, extent, usage, aspect, VK_SAMPLE_COUNT_1_BIT);
}

static inline struct target create_target(VkPhysicalDevice physical, VkDevice device,
                                          VkFormat format, VkExtent3D extent)
{
    return create_attachment(physical, device, format, extent, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT);
}
