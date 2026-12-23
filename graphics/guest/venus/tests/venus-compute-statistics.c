/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_COMPUTE_STATISTICS"
#include "vulkan-render-test.h"
#include "../vn_compute_statistics_runtime.h"

enum { COPY_BYTES = 128, DIRECT_COUNT = 112, INDIRECT_COUNT = 169 };
enum { CLIPPING_BATCH = 70, CLIPPING_BYTES = 32 + CLIPPING_BATCH * 18 * sizeof(float) };

static void barrier(VkCommandBuffer cmd, VkPipelineStageFlags source, VkAccessFlags source_access,
                    VkPipelineStageFlags destination, VkAccessFlags destination_access)
{
    const VkMemoryBarrier memory = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = source_access, .dstAccessMask = destination_access,
    };
    vkCmdPipelineBarrier(cmd, source, destination, 0, 1, &memory, 0, NULL, 0, NULL);
}

static VkPipeline make_pipeline(VkDevice device, VkPipelineLayout layout, const char *path, uint32_t size)
{
    VkShaderModule shader = load_shader(device, path);
    const VkSpecializationMapEntry entry = { .constantID = 7, .size = sizeof(size) };
    const VkSpecializationInfo spec = {
        .mapEntryCount = 1, .pMapEntries = &entry, .dataSize = sizeof(size), .pData = &size,
    };
    const VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT, .layout = layout,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main",
            .pSpecializationInfo = size ? &spec : NULL },
    };
    VkPipeline pipeline;
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "compute-pipeline");
    vkDestroyShaderModule(device, shader, NULL);
    return pipeline;
}

static void run_queries(VkDevice device, VkCommandBuffer cmd, VkQueue queue, VkQueryPool pool, VkPipelineLayout layout,
                        VkDescriptorSet set, const VkPipeline pipelines[3],
                        struct buffer counter, struct buffer copies, VkBuffer args)
{
    const int indirect = pipelines[2] != VK_NULL_HANDLE;
    const uint32_t expected = indirect ? INDIRECT_COUNT : DIRECT_COUNT;
    const uint32_t shader_count = indirect ? (INDIRECT_COUNT - 1) + 10 : DIRECT_COUNT;
    vkResetQueryPool(device, pool, 0, 2);
    uint64_t unavailable[2] = { UINT64_MAX, UINT64_MAX };
    require(vkGetQueryPoolResults(device, pool, 0, 1, sizeof(unavailable), unavailable,
                sizeof(unavailable), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY,
            "query-before-submit");
    require(unavailable[0] == UINT64_MAX && unavailable[1] == 0, "preserve-unavailable-value");

    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "begin");
    vkCmdResetQueryPool(cmd, pool, 0, 2);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    const uint32_t increment = 1;
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(increment), &increment);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[0]);
    vkCmdBeginQuery(cmd, pool, 0, 0);
    vkCmdDispatch(cmd, 3, 2, 2);
    vkCmdDispatch(cmd, 4, 0, 2);
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[1]);
    vkCmdDispatchBase(cmd, 1, 2, 3, 2, 1, 2);
    if (indirect) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[2]);
        vkCmdDispatch(cmd, 1, 1, 1);
        barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[0]);
        vkCmdDispatchIndirect(cmd, args, 16);
        barrier(cmd, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkDispatchIndirectCommand overwritten = { 9, 9, 9 };
        vkCmdUpdateBuffer(cmd, args, 16, sizeof(overwritten), &overwritten);
        /* Force a second reduction batch without running extra shader work. */
        for (unsigned i = 0; i < 63; ++i)
            vkCmdDispatchIndirect(cmd, args, 32);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[1]);
        vkCmdDispatchIndirect(cmd, args, 48);
    }
    vkCmdEndQuery(cmd, pool, 0);
    vkCmdBeginQuery(cmd, pool, 1, 0);
    vkCmdEndQuery(cmd, pool, 1);
    if (indirect) {
        barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdDispatch(cmd, 1, 1, 1);
    }
    const VkQueryResultFlags flags = VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    vkCmdCopyQueryPoolResults(cmd, pool, 0, 2, copies.handle, 16, 24, flags | VK_QUERY_RESULT_64_BIT);
    vkCmdCopyQueryPoolResults(cmd, pool, 0, 2, copies.handle, 64, 12, flags);
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    check(vkEndCommandBuffer(cmd), "end");
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "submit");
    check(vkQueueWaitIdle(queue), "wait");

    uint64_t host[2][3];
    memset(host, 0xa5, sizeof(host));
    check(vkGetQueryPoolResults(device, pool, 0, 2, sizeof(host), host, sizeof(host[0]),
                               flags | VK_QUERY_RESULT_64_BIT), "query-host-results");
    printf(VULKAN_TEST_TAG " COUNTS host=%llu,%llu available=%llu,%llu shader=%u\n",
           (unsigned long long)host[0][0], (unsigned long long)host[1][0],
           (unsigned long long)host[0][1], (unsigned long long)host[1][1], *(const uint32_t *)counter.data);
    require(host[0][0] == expected && host[1][0] == 0, "host-counter");
    require(host[0][1] && host[1][1], "host-availability");
    require(host[0][2] == UINT64_C(0xa5a5a5a5a5a5a5a5) && host[1][2] == host[0][2], "host-stride");
    require(*(const uint32_t *)counter.data == shader_count, "application-shader-counter");
    const uint64_t *wide = copies.data;
    const uint32_t *narrow = copies.data;
    require(wide[2] == expected && wide[3] && wide[5] == 0 && wide[6], "device-result-64");
    require(wide[4] == host[0][2] && wide[7] == host[0][2], "device-stride-64");
    require(narrow[16] == expected && narrow[17] && narrow[19] == 0 && narrow[20], "device-result-32");
    require(narrow[18] == 0xa5a5a5a5u && narrow[21] == narrow[18], "device-stride-32");
    vkResetQueryPool(device, pool, 0, 2);
    require(vkGetQueryPoolResults(device, pool, 0, 1, sizeof(unavailable), unavailable,
                sizeof(unavailable), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY,
            "query-reset");
}

struct clipping_case {
    const char *name;
    uint32_t vertices, flags, clip, cull, expected;
    float data[18];
};

static void run_clipping(VkCommandBuffer cmd, VkQueue queue, VkPipelineLayout layout, VkDescriptorSet set,
                         VkPipeline pipeline, struct buffer capture, struct buffer result)
{
    static const struct clipping_case cases[] = {
        { "inside", 3, VN_CLIPPING_DEPTH, 0, 0, 1,
          { -.5, -.5, .5, 1, .5, -.5, .5, 1, -.5, .5, .5, 1 } },
        { "outside", 3, VN_CLIPPING_DEPTH, 0, 0, 0,
          { 1.25, -.5, .5, 1, 2, -.5, .5, 1, 1.25, .5, .5, 1 } },
        { "split", 3, VN_CLIPPING_DEPTH, 0, 0, 2,
          { -.5, -.5, .5, 1, 2, -.5, .5, 1, -.5, .5, .5, 1 } },
        { "corner", 3, VN_CLIPPING_DEPTH, 0, 0, 2,
          { -1, -1, .5, 1, 3, -1, .5, 1, -1, 3, .5, 1 } },
        { "outside-diagonal", 2, VN_CLIPPING_DEPTH, 0, 0, 0,
          { 2, .5, .5, 1, .5, 2, .5, 1 } },
        { "line-crossing", 2, VN_CLIPPING_DEPTH, 0, 0, 1,
          { -2, 0, .5, 1, 2, 0, .5, 1 } },
        { "zero-to-one", 1, VN_CLIPPING_DEPTH, 0, 0, 0, { 0, 0, -.5, 1 } },
        { "negative-one-to-one", 1, VN_CLIPPING_DEPTH | VN_CLIPPING_NEGATIVE_ONE_TO_ONE, 0, 0, 1,
          { 0, 0, -.5, 1 } },
        { "depth-clamped", 1, 0, 0, 0, 1, { 0, 0, -.5, 1 } },
        { "point-user-planes-only", 1, VN_CLIPPING_DEPTH | VN_CLIPPING_POINT_USER_PLANES_ONLY, 1, 0, 1,
          { 2, 0, .5, 1, .5 } },
        { "user-clip-plane", 3, VN_CLIPPING_DEPTH, 1, 0, 2,
          { -.5, -.5, .5, 1, -.5, .5, -.5, .5, 1, .5, -.5, .5, .5, 1, .5 } },
        { "user-cull-plane", 3, VN_CLIPPING_DEPTH, 1, 1, 0,
          { -.5, -.5, .5, 1, -.5, -1, .5, -.5, .5, 1, .5, -1, -.5, .5, .5, 1, .5, -1 } },
        { "overflow", 1, VN_CLIPPING_DEPTH, 0, 0, 0, { 0, 0, .5, 1 } },
        { "byte-count-triangle", 3, VN_CLIPPING_DEPTH | VN_CLIPPING_CAPTURE_BYTE_COUNT, 0, 0, 2,
          { -.5, -.5, .5, 1, 2, -.5, .5, 1, -.5, .5, .5, 1 } },
        { "byte-count-incomplete", 2, VN_CLIPPING_CAPTURE_BYTE_COUNT, 0, 0, 0, { -2, 0, .5, 1, 2, 0, .5, 1 } },
        { "byte-count-overflow", 1, VN_CLIPPING_CAPTURE_BYTE_COUNT, 0, 0, 0, { 0, 0, .5, 1 } },
        { "byte-count-empty", 1, VN_CLIPPING_CAPTURE_BYTE_COUNT, 0, 0, 0, { 0, 0, .5, 1 } },
        { "gs-cursor-stale-query", 3, VN_CLIPPING_CAPTURE_BYTE_COUNT | VN_CLIPPING_CAPTURE_CURSOR, 0, 0, 1,
          { -.5, -.5, .5, 1, .5, -.5, .5, 1, -.5, .5, .5, 1 } },
        { "vertex-cursor-stale-query", 3, VN_CLIPPING_CAPTURE_BYTE_COUNT | VN_CLIPPING_CAPTURE_CURSOR, 0, 0, 1,
          { -.5, -.5, .5, 1, .5, -.5, .5, 1, -.5, .5, .5, 1 } },
        { "gs-cursor-unsaturated", 1, VN_CLIPPING_CAPTURE_BYTE_COUNT | VN_CLIPPING_CAPTURE_CURSOR, 0, 0, 1,
          { 0, 0, .5, 1 } },
        { "gs-cursor-overflow", 1, VN_CLIPPING_CAPTURE_BYTE_COUNT | VN_CLIPPING_CAPTURE_CURSOR, 1, 0, 0,
          { 0, 0, .5, 1, 1 } },
        { "gs-cursor-no-end", 1, VN_CLIPPING_CAPTURE_BYTE_COUNT | VN_CLIPPING_CAPTURE_CURSOR, 0, 0, 0,
          { 0, 0, .5, 1 } },
    };
    uint64_t *header = capture.data;
    uint32_t *words = result.data;
    const uint64_t initial = UINT32_MAX - 10;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct clipping_case *test = &cases[i];
        const bool byte_count = test->flags & VN_CLIPPING_CAPTURE_BYTE_COUNT;
        const bool overflow = !strcmp(test->name, "overflow") || !strcmp(test->name, "byte-count-overflow");
        const bool incomplete = !strcmp(test->name, "byte-count-incomplete");
        const bool empty = !strcmp(test->name, "byte-count-empty");
        const bool cursor_capture = test->flags & VN_CLIPPING_CAPTURE_CURSOR;
        const bool cursor_overflow = !strcmp(test->name, "gs-cursor-overflow");
        const bool no_end = !strcmp(test->name, "gs-cursor-no-end");
        const bool unsaturated = !strcmp(test->name, "gs-cursor-unsaturated");
        const bool vertex_only = !strcmp(test->name, "vertex-cursor-stale-query");
        const uint32_t capacity = CLIPPING_BATCH - cursor_overflow;
        const uint32_t primitives = capacity - unsaturated;
        const size_t stride = test->vertices * (4 + test->clip + test->cull) * sizeof(float);
        const uint64_t captured = empty ? 0 : (primitives + overflow) * stride + (incomplete ? sizeof(float) : 0);
        header[0] = byte_count ?
            (UINT64_C(0x5a5a5a5a) << 32) | (no_end ? UINT32_MAX : captured) : CLIPPING_BATCH;
        header[1] = byte_count ? UINT64_MAX : (uint64_t)CLIPPING_BATCH + overflow;
        for (unsigned j = 0; j < primitives; ++j)
            memcpy((uint8_t *)(header + 2) + j * stride, test->data, stride);
        words[0] = initial;
        words[1] = 0;
        words[2] = 1;
        words[3] = 0xfeed;
        words[4] = initial;
        words[5] = 0;
        words[6] = words[7] = 0;
        const struct vn_clipping_statistics_push params = {
            .count_word = 0, .availability_word = 2, .primitive_capacity = capacity,
            .vertices_per_primitive = test->vertices, .clip_distances = test->clip,
            .cull_distances = test->cull, .flags = test->flags,
            .geometry_count_word = vertex_only ? UINT32_MAX : 4,
            .clipping_input_word = vertex_only ? UINT32_MAX : 6,
        };
        if (cursor_capture) {
            uint64_t *native = (void *)((uint8_t *)capture.data + vn_clipping_query_offset(&params));
            native[0] = 2 * CLIPPING_BATCH;
            native[1] = native[0] + (cursor_overflow || unsaturated);
        }
        const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        check(vkBeginCommandBuffer(cmd, &begin), "clipping-begin");
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
        vkCmdDispatch(cmd, (CLIPPING_BATCH + VN_CLIPPING_GROUP_SIZE - 1) / VN_CLIPPING_GROUP_SIZE, 1, 1);
        barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        check(vkEndCommandBuffer(cmd), "clipping-end");
        const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1, .pCommandBuffers = &cmd };
        check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "clipping-submit");
        check(vkQueueWaitIdle(queue), "clipping-wait");
        const uint64_t total = ((uint64_t)words[1] << 32) | words[0];
        const uint64_t expected = initial + primitives * test->expected;
        printf(VULKAN_TEST_TAG " CLIPPING case=%s result=%llu expected=%llu valid=%u\n",
               test->name, (unsigned long long)total, (unsigned long long)expected, words[2]);
        const bool valid = !(overflow || incomplete || cursor_overflow || no_end);
        const uint64_t geometry = ((uint64_t)words[5] << 32) | words[4];
        const uint64_t clipping_input = ((uint64_t)words[7] << 32) | words[6];
        const uint32_t emitted = valid && cursor_capture && !vertex_only ? primitives : 0;
        require(total == expected && words[2] == (uint32_t)valid && words[3] == 0xfeed &&
                geometry == initial + emitted && clipping_input == emitted, test->name);
    }
}

enum {
    QUERY_COPY_COUNTERS = 11,
    QUERY_COPY_ROWS = 2,
    QUERY_COPY_MODES = 8,
    QUERY_COPY_SRC_STRIDE = 28,
    QUERY_COPY_DST_STRIDE = 26,
};

static void submit_transfer(VkQueue queue, VkCommandBuffer cmd, VkSemaphore timeline, uint64_t wait_value,
                            uint64_t signal_value)
{
    const VkSemaphoreSubmitInfo wait = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = timeline, .value = wait_value, .stageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT };
    const VkSemaphoreSubmitInfo signal = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = timeline, .value = signal_value, .stageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT };
    const VkCommandBufferSubmitInfo command = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd };
    const VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = wait_value != 0, .pWaitSemaphoreInfos = &wait,
        .signalSemaphoreInfoCount = signal_value != 0, .pSignalSemaphoreInfos = &signal,
        .commandBufferInfoCount = 1, .pCommandBufferInfos = &command };
    check(vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE), "copy-transfer-submit");
}

static void run_query_copy(VkPhysicalDevice physical, VkDevice device, VkCommandPool pool, VkCommandBuffer cmd,
                           VkQueue queue, VkPipelineLayout layout, VkDescriptorSet set, VkPipeline pipeline,
                           struct buffer source, struct buffer destination, bool transfer)
{
    const VkDeviceSize input_size = QUERY_COPY_ROWS * QUERY_COPY_SRC_STRIDE * sizeof(uint32_t);
    const VkDeviceSize output_size = QUERY_COPY_MODES * QUERY_COPY_ROWS * QUERY_COPY_DST_STRIDE * sizeof(uint32_t);
    const VkBufferCopy input_copy = { .size = input_size }, output_copy = { .size = output_size };
    const VkCommandBufferBeginInfo start = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    struct buffer feedback = { 0 }, application = { 0 }, observed = { 0 };
    VkSemaphore timeline = VK_NULL_HANDLE;
    VkCommandBuffer surround[2];
    if (transfer) {
        feedback = create_buffer(physical, device, input_size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        application = create_buffer(physical, device, output_size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        observed = create_buffer(physical, device, output_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        const VkSemaphoreTypeCreateInfo type = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
        const VkSemaphoreCreateInfo semaphore = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type };
        check(vkCreateSemaphore(device, &semaphore, NULL, &timeline), "copy-transfer-semaphore");
        const VkCommandBufferAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2 };
        check(vkAllocateCommandBuffers(device, &allocate, surround), "copy-transfer-command-buffers");
        check(vkBeginCommandBuffer(surround[1], &start), "copy-transfer-consumer-begin");
        vkCmdCopyBuffer(surround[1], application.handle, observed.handle, 1, &output_copy);
        barrier(surround[1], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        check(vkEndCommandBuffer(surround[1]), "copy-transfer-consumer-end");
    }

    check(vkBeginCommandBuffer(cmd, &start), "copy-begin");
    if (transfer) {
        vkCmdCopyBuffer(cmd, feedback.handle, source.handle, 1, &input_copy);
        vkCmdCopyBuffer(cmd, application.handle, destination.handle, 1, &output_copy);
        barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    for (unsigned mode = 0; mode < QUERY_COPY_MODES; mode++) {
        const bool wide = mode & 1;
        const bool availability = mode & 2;
        const bool partial = mode & 4;
        const VkQueryResultFlags flags =
            (wide ? VK_QUERY_RESULT_64_BIT : 0) |
            (availability ? VK_QUERY_RESULT_WITH_AVAILABILITY_BIT : 0) |
            (partial ? VK_QUERY_RESULT_PARTIAL_BIT : 0);
        for (unsigned row = 0; row < QUERY_COPY_ROWS; row++) {
            const struct vn_compute_statistics_push push = {
                .compute_word = 4 + row * QUERY_COPY_SRC_STRIDE,
                .vertices_word = 2 + (mode * QUERY_COPY_ROWS + row) * QUERY_COPY_DST_STRIDE,
                .primitives_word = flags,
                .geometry_word = partial,
                .count = QUERY_COPY_COUNTERS,
                .reduction = VN_STATISTICS_COPY_QUERY,
            };
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
    }
    if (transfer) {
        barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdCopyBuffer(cmd, destination.handle, application.handle, 1, &output_copy);
    } else {
        barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    }
    check(vkEndCommandBuffer(cmd), "copy-end");

    for (unsigned epoch = 0; epoch < QUERY_COPY_ROWS; epoch++) {
        uint32_t input[QUERY_COPY_ROWS][QUERY_COPY_SRC_STRIDE] = { 0 };
        const uint32_t (*output)[QUERY_COPY_ROWS][QUERY_COPY_DST_STRIDE] = transfer ? observed.data : destination.data;
        for (unsigned row = 0; row < QUERY_COPY_ROWS; row++) {
            for (unsigned counter = 0; counter < QUERY_COPY_COUNTERS; counter++) {
                input[row][4 + 2 * counter] = 17 + epoch * 101 + counter;
                input[row][5 + 2 * counter] = counter % 2;
            }
            input[row][4 + 2 * QUERY_COPY_COUNTERS] = row == epoch;
        }
        if (transfer) {
            const uint64_t written = epoch * 2 + 1;
            check(vkResetCommandBuffer(surround[0], 0), "copy-transfer-producer-reset");
            check(vkBeginCommandBuffer(surround[0], &start), "copy-transfer-producer-begin");
            vkCmdUpdateBuffer(surround[0], feedback.handle, 0, input_size, input);
            vkCmdFillBuffer(surround[0], application.handle, 0, output_size, 0xa5a5a5a5u);
            check(vkEndCommandBuffer(surround[0]), "copy-transfer-producer-end");
            submit_transfer(queue, surround[0], timeline, 0, written);
            submit_transfer(queue, cmd, timeline, written, written + 1);
            submit_transfer(queue, surround[1], timeline, written + 1, 0);
        } else {
            memcpy(source.data, input, sizeof(input));
            memset(destination.data, 0xa5, output_size);
            check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "copy-submit");
        }
        check(vkQueueWaitIdle(queue), "copy-wait");
        for (unsigned mode = 0; mode < QUERY_COPY_MODES; mode++) {
            const unsigned step = mode & 1 ? 2 : 1;
            const bool availability = mode & 2;
            const bool partial = mode & 4;
            for (unsigned row = 0; row < QUERY_COPY_ROWS; row++) {
                const bool available = row == epoch;
                uint32_t expected[QUERY_COPY_DST_STRIDE];
                memset(expected, 0xa5, sizeof(expected));
                if (available || partial) {
                    for (unsigned counter = 0; counter < QUERY_COPY_COUNTERS; counter++) {
                        const uint32_t low = input[row][4 + 2 * counter];
                        const uint32_t high = input[row][5 + 2 * counter];
                        expected[2 + step * counter] = available
                            ? (step == 1 && partial && high ? UINT32_MAX : low) : 0;
                        if (step == 2)
                            expected[3 + step * counter] = available ? high : 0;
                    }
                }
                if (availability) {
                    expected[2 + step * QUERY_COPY_COUNTERS] = available;
                    if (step == 2)
                        expected[3 + step * QUERY_COPY_COUNTERS] = 0;
                }
                require(!memcmp(output[mode][row], expected, sizeof(expected)), "copy-result-and-guard");
            }
        }
    }
    if (transfer) {
        vkDestroySemaphore(device, timeline, NULL);
        const struct buffer buffers[] = { observed, application, feedback };
        for (unsigned i = 0; i < sizeof(buffers) / sizeof(buffers[0]); i++) {
            vkUnmapMemory(device, buffers[i].memory);
            vkDestroyBuffer(device, buffers[i].handle, NULL);
            vkFreeMemory(device, buffers[i].memory, NULL);
        }
    }
}

static void run_stream_range(VkCommandBuffer cmd, VkQueue queue, VkPipelineLayout layout,
                             VkDescriptorSet set, VkPipeline pipeline, struct buffer input, struct buffer result)
{
    static const struct {
        uint32_t vertices, instances;
        bool conditional, contributes;
    } cases[] = {
        { 0, 0, false, true },
        { 0, 1, true, false },
        { 3, 0, true, false },
        { 3, 1, true, true },
    };
    const uint64_t native[] = { UINT64_C(0x100000021), UINT64_C(0x200000034) };
    memcpy(input.data, native, sizeof(native));
    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &begin), "range-begin");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const uint32_t fallback[] = { cases[i].vertices, cases[i].instances };
        const struct vn_compute_statistics_push push = {
            .vertices_word = i * sizeof(native) / sizeof(uint32_t), .primitives_word = 1,
            .geometry_word = cases[i].conditional, .count = 2, .reduction = VN_STATISTICS_REDUCE_RANGE_QUERY,
        };
        barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdUpdateBuffer(cmd, input.handle, sizeof(native), sizeof(fallback), fallback);
        barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, 1, 1, 1);
    }
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    check(vkEndCommandBuffer(cmd), "range-end");
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    check(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "range-submit");
    check(vkQueueWaitIdle(queue), "range-wait");
    const uint64_t (*counts)[2] = result.data;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        require(counts[i][0] == (cases[i].contributes ? native[0] : 0) &&
                counts[i][1] == (cases[i].contributes ? native[1] : 0), "range-native-fallback-counts");
}

int main(int argc, char **argv)
{
    const int clipping = argc == 3 && !strcmp(argv[1], "clipping");
    const bool transfer = argc == 3 && !strcmp(argv[1], "copy-transfer");
    const bool copy = transfer || (argc == 3 && !strcmp(argv[1], "copy"));
    const bool range = argc == 3 && !strcmp(argv[1], "stream-range");
    const bool shader_only = clipping || copy || range;
    require(shader_only || argc == 4 || argc == 5,
            "usage: venus-compute-statistics native|trial FIXED.spv SPECIALIZED.spv [PRODUCER.spv] | clipping CLIPPING.spv | copy|copy-transfer|stream-range STATISTICS.spv");
    const int indirect = argc == 5;
    const int native = !strcmp(argv[1], "native");
    require(shader_only || native || !strcmp(argv[1], "trial"), "mode");
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 0;
    check(vkEnumeratePhysicalDevices(instance, &count, NULL), "device-count");
    require(count == 1, "one-device");
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical");
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(physical, &features);
    require(shader_only || features.pipelineStatisticsQuery == (VkBool32)native, "pipeline-statistics-profile");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "queue-memory");
    uint32_t family = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    while (family < count && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        family++;
    free(families);
    require(family < count, "compute-queue");
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const VkPhysicalDeviceMaintenance4Features maintenance = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES,
        .maintenance4 = VK_TRUE };
    const VkPhysicalDeviceTimelineSemaphoreFeatures timeline = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
        .pNext = (void *)&maintenance, .timelineSemaphore = transfer };
    const VkPhysicalDeviceSynchronization2Features sync = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,
        .pNext = (void *)&timeline, .synchronization2 = transfer };
    const VkPhysicalDeviceHostQueryResetFeatures reset = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES,
        .pNext = transfer ? (void *)&sync : (void *)&maintenance, .hostQueryReset = VK_TRUE };
    const VkPhysicalDeviceFeatures enabled = { .pipelineStatisticsQuery = native };
    const VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &reset, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .pEnabledFeatures = &enabled };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    const VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    const VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = bindings };
    VkDescriptorSetLayout set_layout;
    check(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout), "descriptor-layout");
    const VkPushConstantRange push = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .size = copy || range ? sizeof(struct vn_compute_statistics_push) :
                clipping ? sizeof(struct vn_clipping_statistics_push) : sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push };
    VkPipelineLayout layout;
    check(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "layout");
    const VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
    const VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &pool_size };
    VkDescriptorPool descriptors;
    check(vkCreateDescriptorPool(device, &pool_info, NULL, &descriptors), "descriptor-pool");
    const VkDescriptorSetAllocateInfo set_allocate = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptors, .descriptorSetCount = 1, .pSetLayouts = &set_layout };
    VkDescriptorSet set;
    check(vkAllocateDescriptorSets(device, &set_allocate, &set), "descriptor-set");
    const size_t input_size = copy ? QUERY_COPY_ROWS * QUERY_COPY_SRC_STRIDE * sizeof(uint32_t) :
                             clipping ? CLIPPING_BYTES : range ? 32 : sizeof(uint32_t);
    const size_t args_size = copy ? QUERY_COPY_MODES * QUERY_COPY_ROWS * QUERY_COPY_DST_STRIDE * sizeof(uint32_t) : 64;
    struct buffer counter = create_buffer(physical, device, input_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        (transfer || range ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : 0));
    struct buffer copies = create_buffer(physical, device, COPY_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    struct buffer args = create_buffer(physical, device, args_size,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        (transfer ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : 0));
    memset(args.data, 0, args_size);
    memset(counter.data, 0, input_size);
    memset(copies.data, 0xa5, COPY_BYTES);
    const VkDescriptorBufferInfo bindings_info[] = {
        { counter.handle, 0, VK_WHOLE_SIZE },
        { args.handle, 0, VK_WHOLE_SIZE },
    };
    const VkWriteDescriptorSet writes = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
        .descriptorCount = 2, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = bindings_info };
    vkUpdateDescriptorSets(device, 1, &writes, 0, NULL);
    const VkPipeline pipelines[] = {
        make_pipeline(device, layout, argv[2], 0), shader_only ? VK_NULL_HANDLE : make_pipeline(device, layout, argv[3], 5),
        indirect ? make_pipeline(device, layout, argv[4], 0) : VK_NULL_HANDLE,
    };
    const VkQueryPoolCreateInfo query_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = 2,
        .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT };
    VkQueryPool queries = VK_NULL_HANDLE;
    if (!shader_only)
        check(vkCreateQueryPool(device, &query_info, NULL, &queries), "query-pool");
    const VkCommandPoolCreateInfo cmd_pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = clipping || transfer ? VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT : 0,
        .queueFamilyIndex = family };
    VkCommandPool cmd_pool;
    check(vkCreateCommandPool(device, &cmd_pool_info, NULL, &cmd_pool), "command-pool");
    const VkCommandBufferAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = cmd_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &allocate, &cmd), "command-buffer");
    if (copy)
        run_query_copy(physical, device, cmd_pool, cmd, queue, layout, set, pipelines[0], counter, args, transfer);
    else if (range)
        run_stream_range(cmd, queue, layout, set, pipelines[0], counter, args);
    else if (clipping)
        run_clipping(cmd, queue, layout, set, pipelines[0], counter, args);
    else
        run_queries(device, cmd, queue, queries, layout, set, pipelines, counter, copies, args.handle);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    if (copy)
        printf(VULKAN_TEST_TAG " COPY_PASS device=%s counters=%u modes=%u epochs=%u transfer=%u\n", properties.deviceName,
               QUERY_COPY_COUNTERS, QUERY_COPY_MODES, QUERY_COPY_ROWS, transfer);
    else if (range)
        printf(VULKAN_TEST_TAG " STREAM_RANGE_PASS device=%s\n", properties.deviceName);
    else if (clipping)
        printf(VULKAN_TEST_TAG " CLIPPING_PASS device=%s\n", properties.deviceName);
    else
        printf(VULKAN_TEST_TAG " PASS device=%s native=%d count=%u empty=0 host_and_gpu=1 indirect=%d\n",
               properties.deviceName, native, indirect ? INDIRECT_COUNT : DIRECT_COUNT, indirect);

    vkDestroyCommandPool(device, cmd_pool, NULL);
    vkDestroyQueryPool(device, queries, NULL);
    vkDestroyPipeline(device, pipelines[0], NULL);
    vkDestroyPipeline(device, pipelines[1], NULL);
    vkDestroyPipeline(device, pipelines[2], NULL);
    vkDestroyDescriptorPool(device, descriptors, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkUnmapMemory(device, counter.memory);
    vkDestroyBuffer(device, counter.handle, NULL);
    vkFreeMemory(device, counter.memory, NULL);
    vkUnmapMemory(device, args.memory);
    vkDestroyBuffer(device, args.handle, NULL);
    vkFreeMemory(device, args.memory, NULL);
    vkUnmapMemory(device, copies.memory);
    vkDestroyBuffer(device, copies.handle, NULL);
    vkFreeMemory(device, copies.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
