/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_TESSELLATION_DOMAIN"
#include "vulkan-render-test.h"
#include "../vn_tess_domain.h"

enum { BATCH_SIZE = VN_TESS_DOMAIN_WORKGROUP_SIZE, SENTINEL = 0x5a5a5a5a };
_Static_assert(sizeof(struct vn_tess_domain_patch) == 32, "patch layout");
_Static_assert(sizeof(struct vn_tess_domain_counts) == 8, "count layout");
_Static_assert(sizeof(struct vn_tess_domain_point) == 8, "point layout");
_Static_assert(sizeof(struct vn_tess_domain_dispatch) == 12, "push layout");

struct reference {
    struct vn_tess_domain_patch patch;
    struct vn_tess_domain_counts counts;
    struct vn_tess_domain_point points[VN_TESS_MAX_DOMAIN_POINTS];
    uint32_t indices[VN_TESS_MAX_DOMAIN_INDICES];
};

static int read_reference(FILE *input, struct reference *ref)
{
    if (fread(&ref->patch, sizeof(ref->patch), 1, input) != 1) {
        require(feof(input) && !ferror(input), "read-patch");
        return 0;
    }
    require(fread(&ref->counts, sizeof(ref->counts), 1, input) == 1 &&
            ref->counts.points <= VN_TESS_MAX_DOMAIN_POINTS && ref->counts.indices <= VN_TESS_MAX_DOMAIN_INDICES,
            "read-counts");
    require(fread(ref->points, sizeof(*ref->points), ref->counts.points, input) == ref->counts.points &&
            fread(ref->indices, sizeof(*ref->indices), ref->counts.indices, input) == ref->counts.indices,
            "read-reference-output");
    return 1;
}

static void compare_patch(const struct reference *ref, unsigned number, uint32_t stride_points, uint32_t stride_indices,
                          const struct vn_tess_domain_counts *counts, const struct vn_tess_domain_point *points,
                          const uint32_t *indices)
{
    if (ref->counts.points != counts->points || ref->counts.indices != counts->indices) {
        fprintf(stderr, VULKAN_TEST_TAG " patch=%u domain=%u flags=%u counts=%u,%u expected=%u,%u\n", number,
                ref->patch.domain, ref->patch.flags, counts->points, counts->indices, ref->counts.points, ref->counts.indices);
        exit(1);
    }
    const uint32_t used_points = counts->points <= stride_points ? counts->points : 0;
    const uint32_t used_indices = counts->indices <= stride_indices ? counts->indices : 0;
    for (uint32_t i = 0; i < stride_points; ++i) {
        const struct vn_tess_domain_point expected = i < used_points ? ref->points[i] :
            (struct vn_tess_domain_point){ SENTINEL, SENTINEL };
        if (points[i].u != expected.u || points[i].v != expected.v) {
            fprintf(stderr, VULKAN_TEST_TAG " patch=%u point=%u actual=%u,%u expected=%u,%u\n",
                    number, i, points[i].u, points[i].v, expected.u, expected.v);
            exit(1);
        }
    }
    for (uint32_t i = 0; i < stride_indices; ++i) {
        const uint32_t expected = i < used_indices ? ref->indices[i] : SENTINEL;
        if (indices[i] != expected) {
            fprintf(stderr, VULKAN_TEST_TAG " patch=%u index=%u actual=%u expected=%u\n",
                    number, i, indices[i], expected);
            exit(1);
        }
    }
}

int main(int argc, char **argv)
{
    require(argc == 3 || (argc == 4 && !strcmp(argv[3], "--limited")), "usage: shader.spv reference.bin [--limited]");
    FILE *input = fopen(argv[2], "rb");
    require(input != NULL, "open-reference");
    const uint32_t stride_points = argc == 4 ? 18 : VN_TESS_MAX_DOMAIN_POINTS;
    const uint32_t stride_indices = argc == 4 ? 71 : VN_TESS_MAX_DOMAIN_INDICES;
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t physical_count = 1;
    VkPhysicalDevice physical;
    const VkResult enumeration = vkEnumeratePhysicalDevices(instance, &physical_count, &physical);
    require((enumeration == VK_SUCCESS || enumeration == VK_INCOMPLETE) && physical_count, "physical-device");
    uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, NULL);
    VkQueueFamilyProperties *families = calloc(family_count, sizeof(*families));
    require(families != NULL, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families);
    uint32_t family = 0;
    while (family < family_count && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        family++;
    require(family < family_count, "compute-queue-family");
    free(families);
    const VkPhysicalDeviceVulkan13Features features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .maintenance4 = VK_TRUE };
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &features, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    const VkDeviceSize sizes[] = {
        BATCH_SIZE * sizeof(struct vn_tess_domain_patch),
        BATCH_SIZE * sizeof(struct vn_tess_domain_counts),
        BATCH_SIZE * stride_points * sizeof(struct vn_tess_domain_point),
        BATCH_SIZE * stride_indices * sizeof(uint32_t),
    };
    struct buffer buffers[4];
    VkDescriptorSetLayoutBinding bindings[4];
    for (uint32_t i = 0; i < 4; ++i) {
        buffers[i] = create_buffer(physical, device, sizes[i], VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        bindings[i] = (VkDescriptorSetLayoutBinding) { i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    }
    const VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4, .pBindings = bindings };
    VkDescriptorSetLayout set_layout;
    check(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout), "set-layout");
    const VkPushConstantRange push_layout = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct vn_tess_domain_dispatch) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push_layout };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "layout");
    VkShaderModule shader = load_shader(device, argv[1]);
    const VkComputePipelineCreateInfo pipeline_info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = layout,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = shader, .pName = "main" } };
    VkPipeline pipeline;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline), "pipeline");
    vkDestroyShaderModule(device, shader, NULL);
    const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size };
    VkDescriptorPool descriptor_pool;
    check(vkCreateDescriptorPool(device, &pool_info, NULL, &descriptor_pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptor_pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout };
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(device, &set_alloc, &set), "allocate-set");
    VkDescriptorBufferInfo buffer_info[4];
    VkWriteDescriptorSet writes[4];
    for (uint32_t i = 0; i < 4; ++i) {
        buffer_info[i] = (VkDescriptorBufferInfo){ buffers[i].handle, 0, sizes[i] };
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &buffer_info[i] };
    }
    vkUpdateDescriptorSets(device, 4, writes, 0, NULL);

    const VkCommandPoolCreateInfo command_pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family };
    VkCommandPool command_pool;
    check(vkCreateCommandPool(device, &command_pool_info, NULL, &command_pool), "command-pool");
    const VkCommandBufferAllocateInfo command_buffer_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &command_buffer_info, &cmd), "command-buffer");
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    struct reference *reference = calloc(BATCH_SIZE, sizeof(*reference));
    require(reference != NULL, "reference-batch");
    struct vn_tess_domain_patch *patches = buffers[0].data;
    const struct vn_tess_domain_counts *counts = buffers[1].data;
    const struct vn_tess_domain_point *points = buffers[2].data;
    const uint32_t *indices = buffers[3].data;
    size_t total = 0, capacity_misses = 0;
    for (;;) {
        uint32_t length = 0;
        while (length != BATCH_SIZE && read_reference(input, &reference[length])) {
            patches[length] = reference[length].patch;
            length++;
        }
        if (!length)
            break;
        for (uint32_t i = 1; i < 4; ++i)
            memset(buffers[i].data, SENTINEL & 0xff, sizes[i]);
        check(vkResetCommandPool(device, command_pool, 0), "reset-command-pool");
        check(vkBeginCommandBuffer(cmd, &begin), "begin");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
        const struct vn_tess_domain_dispatch push = { length, stride_points, stride_indices };
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, 1, 1, 1);
        const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &barrier, 0, NULL, 0, NULL);
        check(vkEndCommandBuffer(cmd), "end");
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
        check(vkQueueWaitIdle(queue), "wait");
        for (uint32_t i = 0; i < length; ++i) {
            compare_patch(&reference[i], (unsigned)(total + i), stride_points, stride_indices, &counts[i],
                          points + i * stride_points, indices + i * stride_indices);
            capacity_misses += counts[i].points > stride_points || counts[i].indices > stride_indices;
        }
        for (uint32_t i = length; i < BATCH_SIZE; ++i)
            require(counts[i].points == SENTINEL && counts[i].indices == SENTINEL, "unused-invocation");
        total += length;
    }
    require(total > BATCH_SIZE && (argc == 4 ? capacity_misses > 0 : capacity_misses == 0), "coverage");
    printf(VULKAN_TEST_TAG " patches=%zu capacity_misses=%zu\n", total, capacity_misses);
    free(reference);
    fclose(input);
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyDescriptorPool(device, descriptor_pool, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    for (uint32_t i = 0; i < 4; ++i) {
        vkUnmapMemory(device, buffers[i].memory);
        vkDestroyBuffer(device, buffers[i].handle, NULL);
        vkFreeMemory(device, buffers[i].memory, NULL);
    }
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
