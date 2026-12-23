/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_BCN_TRANSFER_ERROR"
#include "vulkan-render-test.h"

enum { WIDTH = 10, HEIGHT = 8, LAYERS = 2, MIP = 1,
       BYTE_COUNT = 2048, PATCH_OFFSET = 416, PIXEL_OFFSET = 1024, COMPUTE_OFFSET = 1536 };
static const uint32_t compute_result[] = { 0x1a2b3c4d, 0xff00ff00 };
static const VkImageUsageFlags transfer_usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
static const VkBufferImageCopy whole = {
    .bufferOffset = 32, .bufferRowLength = 16, .bufferImageHeight = 12,
    .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, MIP, 0, LAYERS },
    .imageExtent = { WIDTH, HEIGHT, 1 },
};
static const VkBufferImageCopy patch = {
    .bufferOffset = PATCH_OFFSET,
    .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, MIP, 1, 1 },
    .imageOffset = { 4, 4, 0 }, .imageExtent = { 4, 4, 1 },
};

static struct target make_image(VkPhysicalDevice physical, VkDevice device, VkFormat format,
                                VkExtent3D extent, unsigned levels, unsigned layers,
                                VkImageUsageFlags usage)
{
    struct target target = { 0 };
    const VkImageCreateInfo create = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = extent,
        .mipLevels = levels, .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage };
    check(vkCreateImage(device, &create, NULL, &target.image), "create-image");
    target.memory = bind_image(physical, device, target.image);
    return target;
}

static void transition(VkCommandBuffer cmd, VkImage image, uint32_t mip, uint32_t layers,
                       VkImageLayout before, VkImageLayout after)
{
    const VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = before == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = after == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ?
            VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = before, .newLayout = after, .image = image,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, layers } };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
}

static VkBufferImageCopy2 copy_region2(VkBufferImageCopy region)
{
    return (VkBufferImageCopy2) { .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
        .bufferOffset = region.bufferOffset, .bufferRowLength = region.bufferRowLength,
        .bufferImageHeight = region.bufferImageHeight, .imageSubresource = region.imageSubresource,
        .imageOffset = region.imageOffset, .imageExtent = region.imageExtent };
}

struct state_probe {
    VkImageView view;
    VkSampler sampler;
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkPipelineLayout layout;
    VkPipeline pipeline;
};

static struct state_probe make_state_probe(VkDevice device, VkImage image, VkFormat format,
                                            VkBuffer buffer, const char *shader_path)
{
    struct state_probe state;
    const VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY, .format = format,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, LAYERS } };
    check(vkCreateImageView(device, &view, NULL, &state.view), "sample-view");
    const VkSamplerCreateInfo sampler = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    check(vkCreateSampler(device, &sampler, NULL, &state.sampler), "sampler");
    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    const VkDescriptorSetLayoutCreateInfo set_layout = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = bindings };
    check(vkCreateDescriptorSetLayout(device, &set_layout, NULL, &state.set_layout), "set-layout");
    const VkDescriptorPoolSize sizes[] = {
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
    };
    const VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = sizes };
    check(vkCreateDescriptorPool(device, &pool, NULL, &state.pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = state.pool, .descriptorSetCount = 1, .pSetLayouts = &state.set_layout };
    check(vkAllocateDescriptorSets(device, &set, &state.set), "allocate-set");
    const VkDescriptorBufferInfo output = { .buffer = buffer, .range = sizeof(compute_result) };
    const VkDescriptorImageInfo sampled = { .sampler = state.sampler, .imageView = state.view,
        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = state.set, .dstBinding = 0,
          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, .pBufferInfo = &output },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = state.set, .dstBinding = 1,
          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &sampled },
    };
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
    const VkPushConstantRange constants = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &state.set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &constants };
    check(vkCreatePipelineLayout(device, &layout, NULL, &state.layout), "sample-pipeline-layout");
    const VkShaderModule shader = load_shader(device, shader_path);
    const VkComputePipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" }, .layout = state.layout };
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &create, NULL, &state.pipeline), "sample-pipeline");
    vkDestroyShaderModule(device, shader, NULL);
    return state;
}

static unsigned test_format(VkPhysicalDevice physical, VkDevice device, VkQueue queue,
                            VkCommandBuffer cmd, VkFormat format, int blocks_only, const char *shader_path)
{
    VkFormatProperties features;
    vkGetPhysicalDeviceFormatProperties(physical, format, &features);
    if (!(features.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) {
        printf("WINETONG_BCN_TRANSFER_FORMAT format=%d transfer_src=0\n", format);
        return 1;
    }
    const unsigned block = format <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK ||
        format == VK_FORMAT_BC4_UNORM_BLOCK || format == VK_FORMAT_BC4_SNORM_BLOCK ? 8 : 16;
    VkBufferImageCopy changed = patch;
    if (block == 8)
        changed.bufferOffset += 8;
    const int blit = !blocks_only && format == VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    const int sample = blit && shader_path;
    const VkImageUsageFlags usage = transfer_usage | (blocks_only ? 0 : VK_IMAGE_USAGE_SAMPLED_BIT);
    VkImageFormatProperties limits;
    check(vkGetPhysicalDeviceImageFormatProperties(physical, format, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits), "image-format-properties");
    require(limits.maxMipLevels >= 2 && limits.maxArrayLayers >= LAYERS &&
        (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT), "image-format-limits");
    const VkImageLayout dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    const VkImageLayout src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const struct target image = make_image(physical, device, format,
        (VkExtent3D) { WIDTH * 2, HEIGHT * 2, 1 }, 2, LAYERS, usage);
    const struct target copy = make_image(physical, device, format,
        (VkExtent3D) { WIDTH, HEIGHT, 1 }, 1, LAYERS, usage);
    struct target rgba = { 0 };
    if (blit)
        rgba = make_image(physical, device, VK_FORMAT_R8G8B8A8_UNORM,
            (VkExtent3D) { WIDTH, HEIGHT, 1 }, 1, 1, transfer_usage);
    const struct buffer upload = create_buffer(physical, device, BYTE_COUNT, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const struct buffer readback = create_buffer(physical, device, BYTE_COUNT,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT | (sample ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0));
    struct state_probe state;
    if (sample)
        state = make_state_probe(device, copy.image, format, readback.handle, shader_path);
    uint8_t *input = upload.data;
    uint8_t expected[BYTE_COUNT];
    memset(input, 0xcc, BYTE_COUNT);
    memset(readback.data, 0xa5, BYTE_COUNT);
    memset(expected, 0xa5, sizeof(expected));
    if (sample)
        memcpy(expected + COMPUTE_OFFSET, compute_result, sizeof(compute_result));
    for (unsigned layer = 0; layer < LAYERS; ++layer) {
        for (unsigned y = 0; y < 2; ++y) {
            for (unsigned x = 0; x < 3; ++x) {
                const size_t offset = 32 + (layer * 12 + y * 4 + x) * block;
                for (unsigned i = 0; i < block; ++i)
                    input[offset + i] = 1 + 13 * layer + 29 * y + 5 * x + 3 * i;
                if (blit)
                    memcpy(input + offset, (uint8_t[8]) { 0x00, 0xf8 }, 8);
                memcpy(expected + offset, input + offset, block);
            }
        }
    }
    memcpy(input + changed.bufferOffset, (uint8_t[16]) { 0xe0, 0x07, 0x82, 0x00 }, block);
    memcpy(expected + 32 + (12 + 4 + 1) * block, input + changed.bufferOffset, block);
    if (blit) {
        for (unsigned y = 0; y < HEIGHT; ++y) {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const int updated = x >= 4 && x < 8 && y >= 4;
                const uint8_t pixel[4] = { updated ? 0 : 255, updated ? 255 : 0, 0, 255 };
                memcpy(expected + PIXEL_OFFSET + 4 * (y * WIDTH + x), pixel, 4);
            }
        }
    }

    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    if (sample) {
        const uint32_t dynamic_offset = COMPUTE_OFFSET;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, state.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, state.layout,
                               0, 1, &state.set, 1, &dynamic_offset);
        vkCmdPushConstants(cmd, state.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t), compute_result);
    }
    transition(cmd, image.image, MIP, LAYERS, VK_IMAGE_LAYOUT_UNDEFINED, dst);
    const VkBufferImageCopy2 region = copy_region2(whole);
    const VkCopyBufferToImageInfo2 writer = { .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
        .srcBuffer = upload.handle, .dstImage = image.image, .dstImageLayout = dst,
        .regionCount = 1, .pRegions = &region };
    PFN_vkCmdCopyBufferToImage2KHR upload_khr = (PFN_vkCmdCopyBufferToImage2KHR)
        vkGetDeviceProcAddr(device, "vkCmdCopyBufferToImage2KHR");
    require(upload_khr != NULL, "copy-buffer-to-image-khr");
    upload_khr(cmd, &writer);
    transition(cmd, image.image, MIP, LAYERS, dst, dst);
    vkCmdCopyBufferToImage(cmd, upload.handle, image.image, dst, 1, &changed);
    transition(cmd, image.image, MIP, LAYERS, dst, src);
    transition(cmd, copy.image, 0, LAYERS, VK_IMAGE_LAYOUT_UNDEFINED, dst);
    const VkImageCopy2 image_region = { .sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2,
        .srcSubresource = whole.imageSubresource, .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, LAYERS },
        .extent = whole.imageExtent };
    const VkCopyImageInfo2 copy_info = { .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2,
        .srcImage = image.image, .srcImageLayout = src, .dstImage = copy.image, .dstImageLayout = dst,
        .regionCount = 1, .pRegions = &image_region };
    vkCmdCopyImage2(cmd, &copy_info);
    transition(cmd, copy.image, 0, LAYERS, dst, src);
    VkBufferImageCopy2 copy_region = region;
    copy_region.imageSubresource.mipLevel = 0;
    const VkCopyImageToBufferInfo2 reader = { .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
        .srcImage = copy.image, .srcImageLayout = src, .dstBuffer = readback.handle,
        .regionCount = 1, .pRegions = &copy_region };
    PFN_vkCmdCopyImageToBuffer2KHR download_khr = (PFN_vkCmdCopyImageToBuffer2KHR)
        vkGetDeviceProcAddr(device, "vkCmdCopyImageToBuffer2KHR");
    require(download_khr != NULL, "copy-image-to-buffer-khr");
    download_khr(cmd, &reader);
    if (blit) {
        transition(cmd, rgba.image, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        const VkImageBlit blit_region = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1 },
            .srcOffsets = { { 0, 0, 0 }, { WIDTH, HEIGHT, 1 } },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .dstOffsets = { { 0, 0, 0 }, { WIDTH, HEIGHT, 1 } } };
        vkCmdBlitImage(cmd, copy.image, src, rgba.image, dst, 1, &blit_region, VK_FILTER_NEAREST);
        transition(cmd, rgba.image, 0, 1, dst, src);
        const VkBufferImageCopy rgba_region = { .bufferOffset = PIXEL_OFFSET,
            .imageExtent = whole.imageExtent, .imageSubresource = blit_region.dstSubresource };
        vkCmdCopyImageToBuffer(cmd, rgba.image, src, readback.handle, 1, &rgba_region);
    }
    if (sample) {
        const VkImageMemoryBarrier sampled = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT, .oldLayout = src,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .image = copy.image,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, LAYERS } };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, NULL, 0, NULL, 1, &sampled);
        vkCmdDispatch(cmd, 1, 1, 1);
    }
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | (sample ? VK_ACCESS_SHADER_WRITE_BIT : 0),
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | (sample ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : 0),
                         VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");
    const uint8_t *actual = readback.data;
    if (sample) {
        uint32_t values[2];
        memcpy(values, actual + COMPUTE_OFFSET, sizeof(values));
        printf("WINETONG_BCN_SAMPLE marker=%08x pixel=%08x\n", values[0], values[1]);
        vkDestroyPipeline(device, state.pipeline, NULL);
        vkDestroyPipelineLayout(device, state.layout, NULL);
        vkDestroyDescriptorPool(device, state.pool, NULL);
        vkDestroyDescriptorSetLayout(device, state.set_layout, NULL);
        vkDestroySampler(device, state.sampler, NULL);
        vkDestroyImageView(device, state.view, NULL);
    }
    unsigned mismatches = 0;
    for (unsigned i = 0; i < BYTE_COUNT; ++i) {
        if (actual[i] == expected[i])
            continue;
        if (mismatches++ == 0)
            printf("WINETONG_BCN_TRANSFER_BYTE format=%d offset=%u actual=%02x expected=%02x\n",
                format, i, actual[i], expected[i]);
    }
    printf("WINETONG_BCN_TRANSFER_FORMAT format=%d mismatches=%u\n", format, mismatches);
    for (unsigned i = 0; i < 2; ++i) {
        const struct buffer buffer = i ? upload : readback;
        vkUnmapMemory(device, buffer.memory);
        vkDestroyBuffer(device, buffer.handle, NULL);
        vkFreeMemory(device, buffer.memory, NULL);
    }
    for (unsigned i = 0; i < (blit ? 3u : 2u); ++i) {
        const struct target target = i == 0 ? image : i == 1 ? copy : rgba;
        vkDestroyImage(device, target.image, NULL);
        vkFreeMemory(device, target.memory, NULL);
    }
    return mismatches != 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const int blocks_only = argc == 2 && !strcmp(argv[1], "--blocks");
    const char *shader_path = argc == 3 && !strcmp(argv[1], "--decode") ? argv[2] : NULL;
    require(argc == 1 || blocks_only || shader_path, "usage: venus-bcn-transfer [--blocks | --decode SPV]");
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "WineTong BCn transfer", .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult devices = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (devices == VK_SUCCESS || devices == VK_INCOMPLETE), "physical-device");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));
    require(queues != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t family = 0;
    for (; family < count; ++family)
        if ((queues[family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
            break;
    free(queues);
    require(family < count, "graphics-compute-queue");
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceFeatures(physical, &supported);
    if (!supported.textureCompressionBC && !blocks_only && !shader_path) {
        printf("WINETONG_BCN_TRANSFER_RESULT formats=0 unsupported=1\n");
        vkDestroyInstance(instance, NULL);
        return 2;
    }
    const VkPhysicalDeviceFeatures features = { .textureCompressionBC = supported.textureCompressionBC && !blocks_only };
    printf("WINETONG_BCN_TRANSFER_MODE blocks_only=%d device_bc=%u\n", blocks_only, supported.textureCompressionBC);
    const char *extensions[] = { VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME };
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &features,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = extensions };
    VkDevice device;
    check(vkCreateDevice(physical, &create, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY };
    unsigned failures = 0;
    for (VkFormat format = VK_FORMAT_BC1_RGB_UNORM_BLOCK; format <= VK_FORMAT_BC7_SRGB_BLOCK; ++format) {
        VkCommandBuffer cmd;
        check(vkAllocateCommandBuffers(device, &alloc, &cmd), "allocate-cmd");
        failures += test_format(physical, device, queue, cmd, format, blocks_only, shader_path);
        vkFreeCommandBuffers(device, pool, 1, &cmd);
    }
    printf("WINETONG_BCN_TRANSFER_RESULT formats=16 failures=%u\n", failures);
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return failures != 0;
}
