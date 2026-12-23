/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "VENUS_ORDERED_SUBMIT"
#include "vulkan-render-test.h"
#include <inttypes.h>
#include "../vn_indirect_count.h"
#include "../vn_ordered_submit_info.h"

static VkSemaphore make_timeline(VkDevice device)
{
    const VkSemaphoreTypeCreateInfo timeline = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    const VkSemaphoreCreateInfo create = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &timeline };
    VkSemaphore semaphore;
    check(vkCreateSemaphore(device, &create, NULL, &semaphore), "create-semaphore");
    return semaphore;
}

static void submit_segment(VkQueue queue, const VkSubmitInfo2 *batch, VkFence fence, bool legacy)
{
    if (!legacy) {
        check(vkQueueSubmit2(queue, 1, batch, fence), "submit2-segment");
        return;
    }

    VkSemaphore wait = VK_NULL_HANDLE, signals[2];
    VkPipelineStageFlags stage = 0;
    uint64_t wait_value = 0, signal_values[2];
    if (batch->waitSemaphoreInfoCount) {
        wait = batch->pWaitSemaphoreInfos[0].semaphore;
        stage = batch->pWaitSemaphoreInfos[0].stageMask;
        wait_value = batch->pWaitSemaphoreInfos[0].value;
    }
    for (uint32_t i = 0; i < batch->signalSemaphoreInfoCount; ++i) {
        signals[i] = batch->pSignalSemaphoreInfos[i].semaphore;
        signal_values[i] = batch->pSignalSemaphoreInfos[i].value;
    }
    const VkTimelineSemaphoreSubmitInfo timeline = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = batch->waitSemaphoreInfoCount, .pWaitSemaphoreValues = &wait_value,
        .signalSemaphoreValueCount = batch->signalSemaphoreInfoCount, .pSignalSemaphoreValues = signal_values };
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &timeline,
        .waitSemaphoreCount = batch->waitSemaphoreInfoCount, .pWaitSemaphores = &wait, .pWaitDstStageMask = &stage,
        .commandBufferCount = 1, .pCommandBuffers = &batch->pCommandBufferInfos[0].commandBuffer,
        .signalSemaphoreCount = batch->signalSemaphoreInfoCount, .pSignalSemaphores = signals };
    check(vkQueueSubmit(queue, 1, &submit, fence), "submit-legacy-segment");
}

static void small_case(VkDevice device, VkQueue queue, VkQueue producer, const VkCommandBuffer *cmd,
                       const struct buffer *source, const struct buffer *feedback, bool legacy, bool native, bool narrow)
{
    const VkSemaphore gate = make_timeline(device), ready = make_timeline(device);
    const VkSemaphore finished[] = { make_timeline(device), make_timeline(device) };
    const uint64_t one = 1, done_values[] = { 3, 7 };
    const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkPipelineStageFlags wait = narrow ? VK_PIPELINE_STAGE_TRANSFER_BIT : all;
    const VkTimelineSemaphoreSubmitInfo time = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &one,
        .signalSemaphoreValueCount = 2, .pSignalSemaphoreValues = done_values };
    const VkSubmitInfo original = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &time,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &ready, .pWaitDstStageMask = &wait,
        .commandBufferCount = 2, .pCommandBuffers = cmd + 1,
        .signalSemaphoreCount = 2, .pSignalSemaphores = finished };
    VkSemaphoreSubmitInfo waits[1], signals[2];
    VkCommandBufferSubmitInfo commands[2];
    VkSubmitInfo2 prefix = { 0 }, suffix = { 0 };
    if (!native) {
        const VkSubmitInfo2 batch = vn_ordered_legacy_info(&original, &time, waits, commands, signals);
        require(vn_ordered_waits_whole_batch(&batch) && vn_ordered_signals_end_batch(&batch), "broad-batch");
        waits[0].stageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        signals[0].stageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        require(!vn_ordered_waits_whole_batch(&batch) && !vn_ordered_signals_end_batch(&batch), "narrow-batch");
        waits[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        signals[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        prefix = vn_ordered_submit_prefix(&batch, 1);
        suffix = vn_ordered_submit_suffix(&batch, 1);
        require(!prefix.signalSemaphoreInfoCount && !suffix.waitSemaphoreInfoCount &&
                suffix.signalSemaphoreInfoCount == 2, "split-ownership");
    }
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence internal = VK_NULL_HANDLE, completion;
    if (!native)
        check(vkCreateFence(device, &fence_info, NULL, &internal), "internal-fence");
    check(vkCreateFence(device, &fence_info, NULL, &completion), "application-fence");

    const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    const uint32_t count = 149, marker = 0x85a4c8bd;
    uint32_t *mapped = feedback->data;
    mapped[0] = mapped[1] = 0;
    check(vkBeginCommandBuffer(cmd[0], &begin), "producer-begin");
    vkCmdUpdateBuffer(cmd[0], source->handle, sizeof(uint32_t), sizeof(count), &count);
    check(vkEndCommandBuffer(cmd[0]), "producer-end");
    const VkTimelineSemaphoreSubmitInfo produce_time = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &one,
        .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &one };
    const VkSubmitInfo produce = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &produce_time,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &gate, .pWaitDstStageMask = &all,
        .commandBufferCount = 1, .pCommandBuffers = cmd,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &ready };
    check(vkQueueSubmit(producer, 1, &produce, VK_NULL_HANDLE), "producer-submit");

    const VkMemoryBarrier visible = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    check(vkBeginCommandBuffer(cmd[1], &begin), "prefix-begin");
    const VkBufferCopy word = vn_indirect_count_copy(sizeof(uint32_t), 0);
    vkCmdCopyBuffer(cmd[1], source->handle, feedback->handle, 1, &word);
    vkCmdPipelineBarrier(cmd[1], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &visible, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd[1]), "prefix-end");
    const VkSemaphoreSignalInfo release = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
        .semaphore = gate, .value = one };
    const uint64_t timeout = UINT64_C(10000000000);
    if (!native) {
        submit_segment(queue, &prefix, internal, legacy);
        require(vkGetFenceStatus(device, internal) == VK_NOT_READY, "prefix-waits-producer");
        check(vkSignalSemaphore(device, &release), "release-producer");
        check(vkWaitForFences(device, 1, &internal, VK_TRUE, timeout), "prefix-complete");
        require(mapped[0] == count && vn_indirect_count_read(mapped, 129) == 129, "visible-count");
        for (unsigned i = 0; i < 2; ++i) {
            uint64_t value;
            check(vkGetSemaphoreCounterValue(device, finished[i], &value), "pending-signal");
            require(!value, "signal-after-suffix");
        }
        require(vkGetFenceStatus(device, completion) == VK_NOT_READY && !mapped[1], "fence-after-suffix");
    }

    check(vkBeginCommandBuffer(cmd[2], &begin), "suffix-begin");
    vkCmdUpdateBuffer(cmd[2], feedback->handle, sizeof(uint32_t), sizeof(marker), &marker);
    vkCmdPipelineBarrier(cmd[2], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &visible, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd[2]), "suffix-end");
    if (!native) {
        submit_segment(queue, &suffix, completion, legacy);
    } else {
        if (legacy) {
            check(vkQueueSubmit(queue, 1, &original, completion), "native-legacy-submit");
        } else {
            const VkSemaphoreSubmitInfo wait = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore = ready, .value = one, .stageMask = narrow ? VK_PIPELINE_STAGE_2_TRANSFER_BIT :
                                                                       VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
            const VkSemaphoreSubmitInfo signal[] = {
                { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = finished[0],
                  .value = done_values[0], .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT },
                { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = finished[1],
                  .value = done_values[1], .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT },
            };
            const VkCommandBufferSubmitInfo cmd_info[] = {
                { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd[1] },
                { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd[2] },
            };
            const VkSubmitInfo2 native_batch = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                .waitSemaphoreInfoCount = 1, .pWaitSemaphoreInfos = &wait,
                .commandBufferInfoCount = 2, .pCommandBufferInfos = cmd_info,
                .signalSemaphoreInfoCount = 2, .pSignalSemaphoreInfos = signal };
            check(vkQueueSubmit2(queue, 1, &native_batch, completion), "native-submit2");
        }
        require(vkGetFenceStatus(device, completion) == VK_NOT_READY, "native-waits-producer");
        check(vkSignalSemaphore(device, &release), "release-producer");
    }
    check(vkWaitForFences(device, 1, &completion, VK_TRUE, timeout), "application-complete");
    uint64_t values[2];
    for (unsigned i = 0; i < 2; ++i)
        check(vkGetSemaphoreCounterValue(device, finished[i], &values[i]), "final-signal");
    const char *api = legacy ? "submit" : "submit2";
    const char *mode = narrow ? "native-narrow" : native ? "native-batch" : "split";
    for (unsigned i = 0; i < 2; ++i) {
        if (values[i] != done_values[i]) {
            fprintf(stderr, VULKAN_TEST_TAG " api=%s mode=%s signal=%u expected=%" PRIu64
                    " actual=%" PRIu64 " values=%" PRIu64 ",%" PRIu64 "\n",
                    api, mode, i, done_values[i], values[i], values[0], values[1]);
        }
    }
    require(values[0] == done_values[0] && values[1] == done_values[1], "application-signal-values");
    require(mapped[0] == count && vn_indirect_count_read(mapped, 129) == 129, "visible-count");
    require(mapped[1] == marker, "suffix-completed");
    vkDestroyFence(device, completion, NULL);
    vkDestroyFence(device, internal, NULL);
    for (unsigned i = 0; i < 2; ++i)
        vkDestroySemaphore(device, finished[i], NULL);
    vkDestroySemaphore(device, ready, NULL);
    vkDestroySemaphore(device, gate, NULL);
    printf(VULKAN_TEST_TAG " api=%s mode=%s producer=%s result=pass\n",
           api, mode, producer == queue ? "same-queue" : "second-queue");
}

int main(int argc, char **argv)
{
    bool legacy = false, native = false, narrow = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--legacy") && !legacy)
            legacy = true;
        else if (!strcmp(argv[i], "--native-batch") && !native)
            native = true;
        else if (!strcmp(argv[i], "--native-narrow") && !narrow)
            narrow = true;
        else
            require(false, "usage: venus-ordered-submit [--legacy] [--native-batch | --native-narrow]");
    }
    require(!native || !narrow, "select-one-native-mode");
    const VkApplicationInfo api = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    const VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &api };
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &count, &physical), "physical");
    require(count == 1, "select-one-icd");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    require(families != NULL, "allocate-queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++family;
    require(family < count, "graphics-queue");
    const uint32_t queue_count = families[family].queueCount >= 2 ? 2 : 1;
    free(families);
    const float priorities[] = { 1, 1 };
    const VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = queue_count, .pQueuePriorities = priorities };
    const VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, .timelineSemaphore = VK_TRUE };
    const VkPhysicalDeviceSynchronization2Features synchronization = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,
        .pNext = (void *)&timeline, .synchronization2 = !legacy };
    const VkDeviceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &synchronization,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info };
    VkDevice device;
    check(vkCreateDevice(physical, &create, NULL, &device), "device");
    VkQueue queue, producer;
    vkGetDeviceQueue(device, family, 0, &queue);
    vkGetDeviceQueue(device, family, queue_count - 1, &producer);
    const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 3 };
    VkCommandBuffer commands[3];
    check(vkAllocateCommandBuffers(device, &allocate, commands), "allocate-commands");
    const struct buffer source = create_buffer(physical, device, 2 * sizeof(uint32_t),
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    const struct buffer feedback = create_buffer(physical, device, 2 * sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    small_case(device, queue, producer, commands, &source, &feedback, legacy, native || narrow, narrow);
    vkDestroyCommandPool(device, pool, NULL);
    vkUnmapMemory(device, feedback.memory);
    vkDestroyBuffer(device, feedback.handle, NULL);
    vkFreeMemory(device, feedback.memory, NULL);
    vkUnmapMemory(device, source.memory);
    vkDestroyBuffer(device, source.handle, NULL);
    vkFreeMemory(device, source.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
