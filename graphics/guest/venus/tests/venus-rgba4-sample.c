/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_RGBA4_SAMPLE_ERROR"
#include "vulkan-render-test.h"

enum { LEVELS = 6, MAX_SIZE = 32, TEXELS = 37449 };

static uint32_t rgba8(unsigned r, unsigned g, unsigned b, unsigned a)
{
    return r * 17 | g * 17 << 8 | b * 17 << 16 | a * 17 << 24;
}

static uint32_t compute_family(VkPhysicalDevice physical)
{
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));
    require(queues != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t graphics_count = 0;
    uint32_t graphics_compute_count = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            graphics_count += queues[i].queueCount;
            if (queues[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
                graphics_compute_count += queues[i].queueCount;
        }
    }
    printf("WINETONG_RGBA4_QUEUES graphics=%u graphics_compute=%u\n", graphics_count, graphics_compute_count);
    unsigned family = 0;
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        family++;
    free(queues);
    require(family < count, "compute-queue");
    return family;
}

static void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout old_layout, VkImageLayout layout,
                       VkPipelineStageFlags src_stage, VkAccessFlags src,
                       VkPipelineStageFlags dst_stage, VkAccessFlags dst)
{
    const VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src, .dstAccessMask = dst, .oldLayout = old_layout, .newLayout = layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, LEVELS, 0, 1 } };
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
}

int main(int argc, char **argv)
{
    require(argc == 3 && (!strcmp(argv[1], "native") || !strcmp(argv[1], "alias")),
            "usage: venus-rgba4-sample native|alias SPV");
    const int alias = !strcmp(argv[1], "alias");
    const VkFormat format = alias ? VK_FORMAT_B4G4R4A4_UNORM_PACK16 : VK_FORMAT_A4R4G4B4_UNORM_PACK16;
    const VkApplicationInfo api = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &api};
    VkInstance instance;
    check(vkCreateInstance(&create, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult result = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (result == VK_SUCCESS || result == VK_INCOMPLETE), "physical-device");
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    const VkImageUsageFlags volume_usage = VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkPhysicalDeviceImageFormatInfo2 query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .format = format,
        .type = VK_IMAGE_TYPE_3D, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = volume_usage };
    VkImageFormatProperties2 limits = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 };
    check(vkGetPhysicalDeviceImageFormatProperties2(physical, &query, &limits), "volume-properties");
    require(limits.imageFormatProperties.maxExtent.depth >= MAX_SIZE &&
        limits.imageFormatProperties.maxMipLevels >= LEVELS &&
        (limits.imageFormatProperties.sampleCounts & VK_SAMPLE_COUNT_1_BIT), "volume-limits");
    const uint32_t family = compute_family(physical);
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    const VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_3D, .format = format, .extent = { MAX_SIZE, MAX_SIZE, MAX_SIZE },
        .mipLevels = LEVELS, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = volume_usage };
    VkImage image;
    check(vkCreateImage(device, &image_info, NULL, &image), "create-volume");
    VkDeviceMemory memory = bind_image(physical, device, image);
    const VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image, .viewType = VK_IMAGE_VIEW_TYPE_3D, .format = format,
        .components = alias ? (VkComponentMapping){ VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R,
                                                   VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_B }
                            : (VkComponentMapping){0},
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, LEVELS, 0, 1 } };
    VkImageView view;
    check(vkCreateImageView(device, &view_info, NULL, &view), "volume-view");
    const VkSamplerCreateInfo sampler_info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = LEVELS - 1 };
    VkSampler sampler;
    check(vkCreateSampler(device, &sampler_info, NULL, &sampler), "sampler");
    const VkDeviceSize bytes = TEXELS * sizeof(uint16_t);
    const VkDeviceSize sample_bytes = LEVELS * 2 * sizeof(uint32_t);
    const struct buffer upload = create_buffer(physical, device, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const struct buffer copy = create_buffer(physical, device, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const struct buffer samples = create_buffer(physical, device, sample_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkBufferImageCopy regions[LEVELS];
    uint16_t *texel = upload.data;
    unsigned pos = 0;
    for (unsigned level = 0; level < LEVELS; level++) {
        const unsigned size = MAX_SIZE >> level;
        regions[level] = (VkBufferImageCopy){ .bufferOffset = pos * sizeof(*texel),
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 }, .imageExtent = { size, size, size } };
        const uint16_t colors[] = { 0xd049 | (level + 1) << 8, 0x50c1 | (level + 9) << 8 };
        for (unsigned i = 0; i < size * size * size; i++)
            texel[pos++] = colors[(i % size) & 1];
    }
    require(pos == TEXELS, "volume-size");

    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    const VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = bindings };
    VkDescriptorSetLayout set_layout;
    check(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout), "descriptor-layout");
    const VkDescriptorPoolSize sizes[] = {{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
                                          { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 }};
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = sizes };
    VkDescriptorPool pool;
    check(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout };
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(device, &set_alloc, &set), "descriptor-set");
    const VkDescriptorImageInfo source = { sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const VkDescriptorBufferInfo output = { samples.handle, 0, sample_bytes };
    const VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &source },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &output },
    };
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "pipeline-layout");
    VkShaderModule shader = load_shader(device, argv[2]);
    const VkComputePipelineCreateInfo pipeline_info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" }, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline), "compute-pipeline");
    vkDestroyShaderModule(device, shader, NULL);

    const VkCommandPoolCreateInfo commands = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family };
    VkCommandPool command_pool;
    check(vkCreateCommandPool(device, &commands, NULL, &command_pool), "command-pool");
    const VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &alloc, &cmd), "command-buffer");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    transition(cmd, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdCopyBufferToImage(cmd, upload.handle, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, LEVELS, regions);
    transition(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_READ_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(cmd, LEVELS, 1, 1);
    transition(cmd, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, copy.handle, LEVELS, regions);
    const VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");

    unsigned failures = memcmp(upload.data, copy.data, bytes) != 0;
    const uint32_t (*pixels)[2] = samples.data;
    fprintf(stdout, "WINETONG_RGBA4_SAMPLE gpu=%s mode=%s mips=%d texels=%d copy_match=%u\n",
            properties.deviceName, argv[1], LEVELS, TEXELS, failures == 0);
    for (unsigned i = 0; i < LEVELS; i++) {
        const uint32_t nearest = rgba8(i + 1, 4, 9, 13);
        const uint32_t filtered = i == LEVELS - 1 ? nearest : rgba8(i + 5, 8, 5, 9);
        failures += pixels[i][0] != nearest || pixels[i][1] != filtered;
        printf("WINETONG_RGBA4_PIXEL mip=%u sample=%08x filtered=%08x expected=%08x,%08x\n",
            i, pixels[i][0], pixels[i][1], nearest, filtered);
    }
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorPool(device, pool, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkDestroySampler(device, sampler, NULL);
    vkDestroyImageView(device, view, NULL);
    vkDestroyImage(device, image, NULL);
    vkFreeMemory(device, memory, NULL);
    const struct buffer buffers[] = { upload, copy, samples };
    for (unsigned i = 0; i < 3; i++) {
        vkUnmapMemory(device, buffers[i].memory);
        vkDestroyBuffer(device, buffers[i].handle, NULL);
        vkFreeMemory(device, buffers[i].memory, NULL);
    }
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return failures != 0;
}
