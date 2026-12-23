/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_VK_VERTEX_INDIRECT_PLAN_ERROR"
#include "vulkan-render-test.h"
#include "vn_indirect_count.h"
#include "vn_vertex_replay.h"

static void check_case(const uint32_t *words, const struct vn_vertex_indirect_control *control,
                       const uint32_t args[5], uint32_t count, uint32_t instances, uint32_t overflow,
                       uint32_t draw_index, uint32_t base_instance)
{
    const uint32_t indexed = control->indexed;
    const bool restart = control->restart_indices != 0;
    const bool one_capture = restart || control->shared_capture;
    const uint32_t expected_header[] = {
        count, instances, args[2 + indexed], args[3 + indexed], indexed, control->restart_indices,
        control->capture_base, draw_index, base_instance, control->shared_capture, control->instance_capture_base,
    };
    const uint32_t expected_commands[] = {
        count, one_capture ? 1 : args[1], args[2], args[3], one_capture ? 0 : args[4],
        (count + VN_VERTEX_REPLAY_LOCAL_SIZE - 1) / VN_VERTEX_REPLAY_LOCAL_SIZE,
        instances ? instances : 1, 1,
        count, instances, indexed ? 0 : args[2],
        restart ? 0 : args[3 + indexed], restart ? args[4] : 0, overflow,
        restart ? (count + VN_VERTEX_RESTART_LOCAL_SIZE - 1) / VN_VERTEX_RESTART_LOCAL_SIZE : 0, 1, 1,
        overflow ? args[0] : 0, args[1], args[2], args[3], indexed ? args[4] : 0,
        control->instance_capture_base ? instances : 0, 1, args[3 + indexed], 0,
    };
    _Static_assert(sizeof(expected_header) == sizeof(struct vn_vertex_replay_draw), "draw header");
    _Static_assert(sizeof(expected_commands) == sizeof(struct vn_vertex_indirect_commands), "indirect commands");
    require(!memcmp(words, expected_header, sizeof(expected_header)), "draw-header");
    require(!memcmp(words + control->commands, expected_commands, sizeof(expected_commands)), "indirect-commands");
}

static void check_count_feedback(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
                                 VkCommandBuffer cmd)
{
    static const struct {
        uint32_t gpu, maximum, expected;
    } cases[] = {
        { 0, UINT32_MAX, 0 },
        { 1, UINT32_MAX, 1 },
        { 128, 129, 128 },
        { 129, 128, 128 },
        { UINT32_MAX, 129, 129 },
        { UINT32_MAX, UINT32_MAX, UINT32_MAX },
        { 7, 0, 0 },
    };
    const uint32_t guard = 0xa5a5a5a5;
    const struct buffer source = create_buffer(physical, dev, 5 * sizeof(uint32_t),
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    const struct buffer feedback = create_buffer(physical, dev, 5 * sizeof(uint32_t),
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkBufferCopy copy = vn_indirect_count_copy(2 * sizeof(uint32_t), 3 * sizeof(uint32_t));
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    check(vkCreateFence(dev, &fence_info, NULL, &fence), "count-fence");
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    const VkMemoryBarrier prepare = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    const VkMemoryBarrier visible = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    uint32_t *mapped = feedback.data;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint32_t uploaded[] = { 11, 22, cases[i].gpu, 44, 55 };
        for (unsigned word = 0; word < 5; ++word)
            mapped[word] = guard;
        check(vkBeginCommandBuffer(cmd, &begin), "count-prefix-begin");
        vkCmdUpdateBuffer(cmd, source.handle, 0, sizeof(uploaded), uploaded);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &prepare, 0, NULL, 0, NULL);
        vkCmdCopyBuffer(cmd, source.handle, feedback.handle, 1, &copy);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &visible, 0, NULL, 0, NULL);
        check(vkEndCommandBuffer(cmd), "count-prefix-end");
        check(vkQueueSubmit(queue, 1, &submit, fence), "count-prefix-submit");
        check(vkWaitForFences(dev, 1, &fence, VK_TRUE, 10 * UINT64_C(1000000000)), "count-prefix-fence");
        require(mapped[3] == cases[i].gpu &&
                vn_indirect_count_read(mapped + 3, cases[i].maximum) == cases[i].expected,
                "count-feedback-clamp");
        require(mapped[0] == guard && mapped[1] == guard && mapped[2] == guard && mapped[4] == guard,
                "count-feedback-single-word");
        check(vkResetFences(dev, 1, &fence), "reset-count-fence");
    }
    printf("WINETONG_VK_INDIRECT_COUNT_FEEDBACK_RESULT cases=%zu\n", sizeof(cases) / sizeof(cases[0]));
    vkDestroyFence(dev, fence, NULL);
    vkUnmapMemory(dev, feedback.memory);
    vkDestroyBuffer(dev, feedback.handle, NULL);
    vkFreeMemory(dev, feedback.memory, NULL);
    vkUnmapMemory(dev, source.memory);
    vkDestroyBuffer(dev, source.handle, NULL);
    vkFreeMemory(dev, source.memory, NULL);
}

static void check_counted_argument_batches(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
                                           VkCommandBuffer cmd, VkCommandBuffer producer)
{
    enum { PREFIX_WORDS = 4, MAX_DRAWS = 129, CAPACITY = 64, MAX_WORDS_PER_DRAW = 7 };
    static const struct {
        uint32_t gpu_count, active_draws;
        bool separate_producer;
    } cases[] = {
        { 0, 0, false }, { 1, 1, true }, { 128, 128, true }, { 129, 129, false }, { 133, 129, true },
    };
    const uint32_t guard = 0xa5a5a5a5;
    uint32_t input[PREFIX_WORDS + MAX_DRAWS * MAX_WORDS_PER_DRAW];
    const struct buffer source = create_buffer(physical, dev, sizeof(input),
        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    const struct buffer feedback = create_buffer(physical, dev,
        PREFIX_WORDS * sizeof(uint32_t) + CAPACITY * sizeof(VkDrawIndexedIndirectCommand) + sizeof(uint32_t),
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    const VkSubmitInfo prefix = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    const VkSubmitInfo prior = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &producer };
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    const VkMemoryBarrier arguments_ready = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    const VkMemoryBarrier visible = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    const VkBufferCopy count_word = vn_indirect_count_copy(sizeof(uint32_t), 2 * sizeof(uint32_t));
    const VkDeviceSize destination = PREFIX_WORDS * sizeof(uint32_t);
    uint32_t *mapped = feedback.data;
    VkFence fence;
    check(vkCreateFence(dev, &fence_info, NULL, &fence), "argument-prefix-fence");
    for (unsigned indexed = 0; indexed < 2; ++indexed) {
        const VkDeviceSize size = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
        for (unsigned padded = 0; padded < 2; ++padded) {
            const struct vn_indirect_draw_layout layout = {
                .offset = PREFIX_WORDS * sizeof(uint32_t), .stride = size + padded * 2 * sizeof(uint32_t),
                .command_size = size,
            };
            memset(input, 0x5a, sizeof(input));
            for (uint32_t i = 0; i < MAX_DRAWS; ++i) {
                const uint32_t vertices = i % 7 ? 3 + i : 0;
                const VkDrawIndirectCommand draw = { vertices, 1 + i % 3, i * 3, 11 + i };
                const VkDrawIndexedIndirectCommand draw_indexed = { vertices, 1 + i % 3, i * 3, -(int32_t)i, 11 + i };
                char *dst = (char *)input + layout.offset + i * layout.stride;
                memcpy(dst, indexed ? (const void *)&draw_indexed : (const void *)&draw, size);
            }
            for (unsigned test = 0; test < sizeof(cases) / sizeof(cases[0]); ++test) {
                input[1] = cases[test].gpu_count;
                memset(mapped, 0xa5, destination + CAPACITY * sizeof(VkDrawIndexedIndirectCommand) + sizeof(uint32_t));
                check(vkBeginCommandBuffer(cmd, &begin), "argument-prefix-begin");
                if (!cases[test].separate_producer)
                    vkCmdUpdateBuffer(cmd, source.handle, 0, sizeof(input), input);
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     0, 1, &arguments_ready, 0, NULL, 0, NULL);
                vkCmdCopyBuffer(cmd, source.handle, feedback.handle, 1, &count_word);
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                     0, 1, &visible, 0, NULL, 0, NULL);
                check(vkEndCommandBuffer(cmd), "argument-prefix-end");
                if (cases[test].separate_producer) {
                    /* A GPU producer recorded later can precede the prefix on the queue. */
                    check(vkBeginCommandBuffer(producer, &begin), "argument-producer-begin");
                    vkCmdUpdateBuffer(producer, source.handle, 0, sizeof(input), input);
                    check(vkEndCommandBuffer(producer), "argument-producer-end");
                    check(vkQueueSubmit(queue, 1, &prior, VK_NULL_HANDLE), "argument-producer-submit");
                }
                check(vkQueueSubmit(queue, 1, &prefix, fence), "argument-prefix-submit");
                check(vkWaitForFences(dev, 1, &fence, VK_TRUE, 10 * UINT64_C(1000000000)), "argument-prefix-wait");
                const uint32_t actual = vn_indirect_count_read(mapped + 2, MAX_DRAWS);
                require(actual == cases[test].active_draws && mapped[2] == cases[test].gpu_count, "argument-active-count");
                check(vkResetFences(dev, 1, &fence), "argument-fence-reset");
                VkBufferCopy copies[CAPACITY];
                uint32_t first = 0;
                while (first < actual) {
                    const struct vn_indirect_copy_batch batch =
                        vn_indirect_draw_copy_batch(&layout, actual, first, CAPACITY, destination, copies);
                    require(batch.draw_count && batch.draw_count <= CAPACITY &&
                            batch.region_count == (padded ? batch.draw_count : 1), "argument-copy-plan");
                    memset((char *)mapped + destination, 0xa5, CAPACITY * size + sizeof(uint32_t));
                    check(vkBeginCommandBuffer(cmd, &begin), "argument-batch-begin");
                    vkCmdCopyBuffer(cmd, source.handle, feedback.handle, batch.region_count, copies);
                    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                         0, 1, &visible, 0, NULL, 0, NULL);
                    check(vkEndCommandBuffer(cmd), "argument-batch-end");
                    check(vkQueueSubmit(queue, 1, &prefix, fence), "argument-batch-submit");
                    check(vkWaitForFences(dev, 1, &fence, VK_TRUE, 10 * UINT64_C(1000000000)), "argument-batch-wait");
                    for (uint32_t slot = 0; slot < batch.draw_count; ++slot) {
                        const uint32_t ordinal = first + slot;
                        const char *expected = (const char *)input + layout.offset + ordinal * layout.stride;
                        const char *result = (const char *)mapped + destination + slot * size;
                        require(!memcmp(result, expected, size), "argument-ordinal-and-bytes");
                    }
                    uint32_t end_guard;
                    memcpy(&end_guard, (const char *)mapped + destination + batch.draw_count * size, sizeof(end_guard));
                    require(mapped[3] == guard && end_guard == guard, "argument-batch-range");
                    check(vkResetFences(dev, 1, &fence), "argument-fence-reset");
                    first += batch.draw_count;
                }
                require(!vn_indirect_draw_copy_batch(&layout, actual, first, CAPACITY, destination, copies).region_count,
                        "argument-empty-remainder");
            }
        }
    }
    const struct vn_indirect_draw_layout large = { .offset = UINT64_C(0x100000004), .stride = 28, .command_size = 20 };
    VkBufferCopy tail[2];
    const struct vn_indirect_copy_batch last_batch =
        vn_indirect_draw_copy_batch(&large, UINT32_MAX, UINT32_MAX - 2, 2, 0, tail);
    require(last_batch.draw_count == 2 && last_batch.region_count == 2 &&
            tail[1].srcOffset == large.offset + (UINT32_MAX - UINT64_C(1)) * large.stride, "argument-64-bit-offset");
    printf("WINETONG_VK_COUNTED_ARGUMENT_BATCHES_RESULT cases=%zu max_draws=%u capacity=%u\n",
           4 * sizeof(cases) / sizeof(cases[0]), MAX_DRAWS, CAPACITY);
    vkDestroyFence(dev, fence, NULL);
    vkUnmapMemory(dev, feedback.memory);
    vkDestroyBuffer(dev, feedback.handle, NULL);
    vkFreeMemory(dev, feedback.memory, NULL);
    vkUnmapMemory(dev, source.memory);
    vkDestroyBuffer(dev, source.handle, NULL);
    vkFreeMemory(dev, source.memory, NULL);
}

static void check_instance_batch_limits(void)
{
    const struct {
        uint32_t records, groups_x, groups_y;
        uint32_t vertices, instances, first;
        uint32_t clip_capacity, primitives, amplification;
        uint32_t capacity;
    } cases[] = {
        { 100, 16, 8, 10, 22, 5, 0, 0, 0, 8 },
        { 100, 16, 40, 10, 22, 5, 0, 0, 0, 10 },
        { 100, 16, 40, 101, 2, 5, 0, 0, 0, 0 },
        { 1000, 1, 40, 17, 2, 5, 0, 0, 0, 0 },
        { 1000, 16, 40, 4, 8, UINT32_MAX - 6, 0, 0, 0, 0 },
        { 1000, 16, 3, 4, 8, UINT32_MAX - 7, 0, 0, 0, 3 },
        { 1000, 16, 40, 0, 8, 7, 0, 0, 0, 0 },
        { 0, 0, 0, 4, 8, 7, 0, 0, 0, 0 },
        /* The four-vertex strip and three-index triangle have different bounds. */
        { 174757, 65535, 65535, 4, 262144, 2, 32768, 2, 1, 16384 },
        { 149791, 65535, 65535, 3, 262144, 4, 32768, 1, 1, 32768 },
        { 140000, 65535, 65535, 6, 30000, 4, 32768, 2, 16, 1024 },
        { 140000, 65535, 65535, 6, 30000, 4, 32768, 2, 32768, 0 },
        { 1000, 16, 40, 2, 8, 7, 32768, 0, 1, 40 },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct vn_vertex_replay_limits limits = {
            .records = cases[i].records, .groups_x = cases[i].groups_x, .groups_y = cases[i].groups_y,
            .clip_capacity = cases[i].clip_capacity, .clip_amplification = cases[i].amplification,
        };
        require(vn_vertex_replay_batch_limit(&limits, cases[i].vertices, cases[i].instances,
                                             cases[i].first, cases[i].primitives) == cases[i].capacity,
                "instance-batch-limit");
    }
    printf("WINETONG_VK_INSTANCE_BATCH_LIMITS cases=%zu\n", sizeof(cases) / sizeof(cases[0]));
}

int main(int argc, char **argv)
{
    require(argc == 2, "usage-planner-spv");
    check_instance_batch_limits();
    const VkApplicationInfo api = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .apiVersion = VK_API_VERSION_1_1 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &api };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult result = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (result == VK_SUCCESS || result == VK_INCOMPLETE), "physical-device");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        ++family;
    free(families);
    require(family < count, "compute-queue");

    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkDeviceCreateInfo dev_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info };
    VkDevice dev;
    check(vkCreateDevice(physical, &dev_info, NULL, &dev), "device");
    VkQueue queue;
    vkGetDeviceQueue(dev, family, 0, &queue);

    struct buffer output = create_buffer(physical, dev, 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                           VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkDescriptorSetLayoutBinding binding = { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    const VkDescriptorSetLayoutCreateInfo set_layout_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding };
    VkDescriptorSetLayout set_layout;
    check(vkCreateDescriptorSetLayout(dev, &set_layout_info, NULL, &set_layout), "set-layout");
    const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    const VkDescriptorPoolCreateInfo desc_pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size };
    VkDescriptorPool desc_pool;
    check(vkCreateDescriptorPool(dev, &desc_pool_info, NULL, &desc_pool), "descriptor-pool");
    const VkDescriptorSetAllocateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = desc_pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout };
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(dev, &set_info, &set), "descriptor-set");
    const VkDescriptorBufferInfo buffer_info = { .buffer = output.handle, .range = VK_WHOLE_SIZE };
    const VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffer_info };
    vkUpdateDescriptorSets(dev, 1, &write, 0, NULL);
    const VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct vn_vertex_indirect_control) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(dev, &layout_info, NULL, &layout), "pipeline-layout");
    VkShaderModule shader = load_shader(dev, argv[1]);
    const VkComputePipelineCreateInfo pipeline_info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main" }, .layout = layout };
    VkPipeline pipeline;
    check(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline), "pipeline");

    const VkCommandPoolCreateInfo cmd_pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family };
    VkCommandPool cmd_pool;
    check(vkCreateCommandPool(dev, &cmd_pool_info, NULL, &cmd_pool), "command-pool");
    const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = cmd_pool, .commandBufferCount = 2 };
    VkCommandBuffer commands[2];
    check(vkAllocateCommandBuffers(dev, &cmd_info, commands), "command-buffer");
    VkCommandBuffer cmd = commands[0];
    check_count_feedback(physical, dev, queue, cmd);
    check_counted_argument_batches(physical, dev, queue, cmd, commands[1]);
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
        .pCommandBuffers = &cmd };
    const VkMemoryBarrier readback = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    const struct {
        uint32_t args[5], indexed, count, instances, overflow, restart_indices;
        bool force_native;
    } cases[] = {
        { { 17, 2, 9, 3, 0 }, 0, 17, 2, 0, 0, false }, /* Exactly 34 records and two X groups. */
        { { 18, 2, 9, 3, 0 }, 0, 0, 0, 1, 0, false },
        { { 17, 2, 3, (uint32_t)-2, 5 }, 1, 17, 2, 0, 0, false },
        { { 33, 1, 3, (uint32_t)-2, 5 }, 1, 0, 0, 1, 0, false }, /* X group limit. */
        { { 2, 5, 9, 3, 0 }, 0, 0, 0, 1, 0, false }, /* Y group limit. */
        { { UINT32_MAX, UINT32_MAX, 9, 3, 0 }, 0, 0, 0, 1, 0, false },
        { { 0, UINT32_MAX, 9, 3, 0 }, 0, 0, 0, 0, 0, false },
        { { UINT32_MAX, 0, 9, 3, 0 }, 0, 0, 0, 0, 0, false },
        { { 1, 1, 3, (uint32_t)-2, 5 }, 1, 1, 1, 0, 0, false }, /* Reuse after failed and empty draws. */
        { { 65, 2, 3, (uint32_t)-2, 5 }, 1, 65, 2, 0, 24, false }, /* Two restart workgroups. */
        { { 66, 2, 3, (uint32_t)-2, 5 }, 1, 0, 0, 1, 24, false },
        { { 65, 0, 3, (uint32_t)-2, 5 }, 1, 0, 0, 0, 24, false },
        { { 17, 2, 9, 3, 0 }, 0, 17, 2, 0, 0, true },
        { { 17, 2, 3, (uint32_t)-2, 5 }, 1, 17, 2, 0, 0, true },
        { { 0, 2, 9, 3, 0 }, 0, 0, 0, 0, 0, true },
    };
    unsigned passed = 0;
    for (uint32_t mode = 0; mode < 4; ++mode) {
        const bool dynamic = mode != 0;
        const bool shared = mode >= 2;
        for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            if (shared && !cases[i].indexed)
                continue;
            const struct vn_vertex_indirect_control control = {
                .commands = 32, .max_records = cases[i].restart_indices ? 130 : 34, .capture_base = 16,
                .max_groups_x = cases[i].restart_indices ? 9 : 2, .max_groups_y = 4,
                .indexed = cases[i].indexed, .draw_index = i, .restart_indices = cases[i].restart_indices,
                .draw_index_from_buffer = dynamic, .base_instance_from_buffer = dynamic, .shared_capture = shared,
                .instance_capture_base = mode == 3 ? 24 : 0,
            };
            uint32_t *mapped = output.data;
            memcpy(mapped + control.commands, cases[i].args, sizeof(cases[i].args));
            check(vkBeginCommandBuffer(cmd, &begin), "begin");
            const uint32_t metadata[] = { i == 0 ? 64 : 128 + i, 0x87654321 - i, cases[i].force_native };
            const VkDeviceSize index_offset = control.commands * sizeof(uint32_t) +
                                             offsetof(struct vn_vertex_indirect_commands, dispatch);
            vkCmdUpdateBuffer(cmd, output.handle, index_offset, sizeof(metadata), metadata);
            const VkMemoryBarrier before_shader = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 1, &before_shader, 0, NULL, 0, NULL);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(control), &control);
            vkCmdDispatch(cmd, 1, 1, 1);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &readback, 0, NULL, 0, NULL);
            check(vkEndCommandBuffer(cmd), "end");
            check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
            check(vkQueueWaitIdle(queue), "wait");
            const uint32_t draw_index = dynamic ? metadata[0] : i;
            const uint32_t base_instance = dynamic ? metadata[1] : cases[i].args[3 + cases[i].indexed];
            const bool bypass = dynamic && cases[i].force_native && cases[i].count;
            check_case(mapped, &control, cases[i].args, bypass ? 0 : cases[i].count,
                       bypass ? 0 : cases[i].instances, cases[i].overflow || bypass, draw_index, base_instance);
            passed++;
        }
    }
    printf("WINETONG_VK_VERTEX_INDIRECT_PLAN_RESULT cases=%u\n", passed);
    vkDestroyCommandPool(dev, cmd_pool, NULL);
    vkDestroyPipeline(dev, pipeline, NULL);
    vkDestroyShaderModule(dev, shader, NULL);
    vkDestroyPipelineLayout(dev, layout, NULL);
    vkDestroyDescriptorPool(dev, desc_pool, NULL);
    vkDestroyDescriptorSetLayout(dev, set_layout, NULL);
    vkUnmapMemory(dev, output.memory);
    vkDestroyBuffer(dev, output.handle, NULL);
    vkFreeMemory(dev, output.memory, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
