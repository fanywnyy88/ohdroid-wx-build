/* SPDX-License-Identifier: GPL-2.0-or-later */
#define VULKAN_TEST_TAG "WINETONG_VENUS_QUEUES_ERROR"
#include "vulkan-render-test.h"

enum { WORDS = 1024, BYTES = WORDS * sizeof(uint32_t), ROUNDS = 16 };

static unsigned select_queues(VkPhysicalDevice physical, uint32_t family[2], uint32_t index[2])
{
    uint32_t count = 0;
    unsigned selected = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    require(count != 0, "queue-families");
    VkQueueFamilyProperties *properties = calloc(count, sizeof(*properties));
    require(properties != NULL, "queue-properties");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, properties);
    for (uint32_t i = 0; i < count; ++i) {
        printf("WINETONG_VENUS_QUEUE_FAMILY index=%u count=%u flags=%#x\n",
               i, properties[i].queueCount, properties[i].queueFlags);
        if (!(properties[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)))
            continue;
        for (uint32_t q = 0; q < properties[i].queueCount && selected < 2; ++q) {
            family[selected] = i;
            index[selected] = q;
            ++selected;
        }
    }
    free(properties);
    require(selected != 0, "transfer-queue");
    return selected;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1 };
    const VkInstanceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    check(vkCreateInstance(&create, NULL, &instance), "instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumeration = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (enumeration == VK_SUCCESS || enumeration == VK_INCOMPLETE), "physical-device");

    uint32_t family[2] = {0}, index[2] = {0};
    const unsigned queues = select_queues(physical, family, index);
    const int separate_families = queues == 2 && family[0] != family[1];
    const float priorities[] = {1.0f, 1.0f};
    const VkDeviceQueueCreateInfo queue_info[] = {
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family[0],
          .queueCount = separate_families ? 1 : queues, .pQueuePriorities = priorities },
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family[1],
          .queueCount = 1, .pQueuePriorities = priorities },
    };
    const VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = separate_families ? 2 : 1, .pQueueCreateInfos = queue_info };
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "device");

    const VkBufferCreateInfo storage_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = queues * BYTES, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = separate_families ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = separate_families ? 2 : 0, .pQueueFamilyIndices = family };
    const struct buffer storage = create_buffer_from_info(physical, device, &storage_info, 0);
    VkQueue queue[2];
    VkCommandPool pool[2];
    VkCommandBuffer fill[2], copy[2];
    VkSemaphore ready[2];
    VkFence complete[2];
    struct buffer output[2];
    for (unsigned q = 0; q < queues; ++q) {
        vkGetDeviceQueue(device, family[q], index[q], &queue[q]);
        const VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family[q] };
        check(vkCreateCommandPool(device, &pool_info, NULL, &pool[q]), "command-pool");
        const VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool[q], .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        check(vkAllocateCommandBuffers(device, &cmd_info, &fill[q]), "fill-command-buffer");
        check(vkAllocateCommandBuffers(device, &cmd_info, &copy[q]), "copy-command-buffer");
        const VkSemaphoreCreateInfo sem_info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        check(vkCreateSemaphore(device, &sem_info, NULL, &ready[q]), "semaphore");
        check(vkCreateFence(device, &fence_info, NULL, &complete[q]), "fence");
        output[q] = create_buffer(physical, device, BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        check(vkBeginCommandBuffer(copy[q], &begin), "begin-copy");
        const unsigned producer = (q + 1) % queues;
        const VkBufferCopy range = { .srcOffset = producer * BYTES, .size = BYTES };
        vkCmdCopyBuffer(copy[q], storage.handle, output[q].handle, 1, &range);
        const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(copy[q], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &barrier, 0, NULL, 0, NULL);
        check(vkEndCommandBuffer(copy[q]), "end-copy");
    }
    if (queues == 2)
        require(queue[0] != queue[1], "distinct-queues");

    for (unsigned round = 0; round < ROUNDS; ++round) {
        uint32_t pattern[2];
        for (unsigned q = 0; q < queues; ++q) {
            pattern[q] = UINT32_C(0xda403000) + round * 2 + q;
            const VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
            check(vkBeginCommandBuffer(fill[q], &begin), "begin-fill");
            vkCmdFillBuffer(fill[q], storage.handle, q * BYTES, BYTES, pattern[q]);
            check(vkEndCommandBuffer(fill[q]), "end-fill");
            const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
                .pCommandBuffers = &fill[q], .signalSemaphoreCount = 1, .pSignalSemaphores = &ready[q] };
            check(vkQueueSubmit(queue[q], 1, &submit, VK_NULL_HANDLE), "submit-fill");
        }
        for (unsigned q = 0; q < queues; ++q) {
            const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
                .pCommandBuffers = &copy[q], .waitSemaphoreCount = 1,
                .pWaitSemaphores = &ready[(q + 1) % queues], .pWaitDstStageMask = &stage };
            check(vkQueueSubmit(queue[q], 1, &submit, complete[q]), "submit-copy");
        }
        check(vkWaitForFences(device, queues, complete, VK_TRUE, UINT64_C(5000000000)), "wait-for-copies");
        for (unsigned q = 0; q < queues; ++q) {
            const uint32_t *data = output[q].data;
            for (unsigned word = 0; word < WORDS; ++word)
                require(data[word] == pattern[(q + 1) % queues], "copied-word");
        }
        check(vkResetFences(device, queues, complete), "reset-fences");
    }

    for (unsigned q = 0; q < queues; ++q) {
        vkUnmapMemory(device, output[q].memory);
        vkDestroyBuffer(device, output[q].handle, NULL);
        vkFreeMemory(device, output[q].memory, NULL);
        vkDestroyFence(device, complete[q], NULL);
        vkDestroySemaphore(device, ready[q], NULL);
        vkDestroyCommandPool(device, pool[q], NULL);
    }
    vkUnmapMemory(device, storage.memory);
    vkDestroyBuffer(device, storage.handle, NULL);
    vkFreeMemory(device, storage.memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    printf("WINETONG_VENUS_QUEUES_PASS queues=%u rounds=%u words=%u\n", queues, ROUNDS, WORDS * ROUNDS * queues);
    return 0;
}
