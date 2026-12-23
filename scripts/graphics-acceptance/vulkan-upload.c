// SPDX-License-Identifier: GPL-2.0-or-later
#define _POSIX_C_SOURCE 200809L
#include <vulkan/vulkan.h>

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { Width = 1920, Height = 1080, Bytes = Width * Height * 4 };
enum { Rounds = 3, Warmup = 3, Samples = 24 };
enum { Page = 4096 };

#ifdef CACHED_STAGING_COMPARISON
// The test renderer recognizes this allocation size for one upload-only buffer.
enum { CachedProbeAllocation = 0x8d4000, DirectProbeAllocation = 0x8d8000, VectorProbeAllocation = 0x8dc000 };
#endif

typedef void *(*copy_fn)(void *, const void *, size_t);
struct copy_case {
    const char *name;
    copy_fn copy;
    int hot_page;
};

static copy_fn volatile copy_bytes = memcpy;

static void require(int condition, const char *step)
{
    if (condition)
        return;
    fprintf(stderr, "vulkan-upload: %s\n", step);
    exit(EXIT_FAILURE);
}

static void check(VkResult result, const char *step)
{
    if (result == VK_SUCCESS)
        return;
    fprintf(stderr, "vulkan-upload: %s: VkResult=%d\n", step, result);
    exit(EXIT_FAILURE);
}

static uint64_t now_ns(clockid_t clock)
{
    struct timespec now;
    require(clock_gettime(clock, &now) == 0, "clock_gettime failed");
    return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}

static VkPhysicalDevice select_device(VkInstance instance, const char *name)
{
    VkPhysicalDevice devices[16];
    uint32_t count = sizeof(devices) / sizeof(devices[0]);
    check(vkEnumeratePhysicalDevices(instance, &count, devices), "enumerate devices");
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(devices[i], &props);
        if (strstr(props.deviceName, name)) {
            printf("device\t%s\tapi=0x%x\tdriver=0x%x\tvendor=0x%x\tdevice=0x%x\n",
                   props.deviceName, props.apiVersion, props.driverVersion, props.vendorID, props.deviceID);
            return devices[i];
        }
    }
    require(0, "requested Vulkan device unavailable");
    return VK_NULL_HANDLE;
}

static uint32_t graphics_family(VkPhysicalDevice physical)
{
    VkQueueFamilyProperties props[32];
    uint32_t count = sizeof(props) / sizeof(props[0]);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, props);
    for (uint32_t i = 0; i < count; ++i)
        if (props[i].queueCount && (props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            return i;
    require(0, "no graphics queue");
    return 0;
}

static VkDeviceMemory allocate(VkDevice device, const VkPhysicalDeviceMemoryProperties *props,
    VkMemoryRequirements req, VkMemoryPropertyFlags flags, const char *name)
{
    uint32_t index = 0;
    while (index < props->memoryTypeCount && (!(req.memoryTypeBits & (1u << index)) ||
           (props->memoryTypes[index].propertyFlags & flags) != flags))
        ++index;
    require(index < props->memoryTypeCount, name);
    printf("allocation\t%s\tindex=%u\tflags=0x%x\tmask=0x%x\tbytes=%" PRIu64 "\n",
           name, index, props->memoryTypes[index].propertyFlags, req.memoryTypeBits, req.size);
    const VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size, .memoryTypeIndex = index};
    VkDeviceMemory memory;
    check(vkAllocateMemory(device, &info, NULL, &memory), name);
    return memory;
}

struct mapped_buffer {
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *data;
};

static struct mapped_buffer make_buffer(VkDevice device, const VkPhysicalDeviceMemoryProperties *props,
    VkBufferUsageFlags usage, VkDeviceSize allocation_size, const char *name)
{
    struct mapped_buffer result;
    const VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = Bytes, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    check(vkCreateBuffer(device, &info, NULL, &result.buffer), name);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, result.buffer, &req);
    if (allocation_size) {
        require(req.size <= allocation_size, "probe allocation is smaller than the buffer requirement");
        req.size = allocation_size;
    }
    result.memory = allocate(device, props, req,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, name);
    check(vkBindBufferMemory(device, result.buffer, result.memory, 0), "bind buffer");
    check(vkMapMemory(device, result.memory, 0, VK_WHOLE_SIZE, 0, &result.data), "map buffer");
    return result;
}

static void release_buffer(VkDevice device, struct mapped_buffer buffer)
{
    vkUnmapMemory(device, buffer.memory);
    vkDestroyBuffer(device, buffer.buffer, NULL);
    vkFreeMemory(device, buffer.memory, NULL);
}

static void record_commands(VkCommandBuffer upload, VkCommandBuffer verify, VkImage image,
    VkBuffer staging, VkBuffer readback)
{
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    const VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {Width, Height, 1}};
    VkImageMemoryBarrier image_barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .image = image,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};

    check(vkBeginCommandBuffer(upload, &begin), "begin upload");
    vkCmdPipelineBarrier(upload, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &image_barrier);
    vkCmdCopyBufferToImage(upload, staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    check(vkEndCommandBuffer(upload), "end upload");

    check(vkBeginCommandBuffer(verify, &begin), "begin readback");
    image_barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    image_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    image_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(verify, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &image_barrier);
    vkCmdCopyImageToBuffer(verify, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    const VkMemoryBarrier host = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(verify, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &host, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(verify), "end readback");
}

struct copy_time { uint64_t wall_ns; uint64_t cpu_ns; };

static struct copy_time time_copy(void *dst, const void *src)
{
    uint64_t cpu = now_ns(CLOCK_THREAD_CPUTIME_ID);
    uint64_t wall = now_ns(CLOCK_MONOTONIC);
    copy_bytes(dst, src, Bytes);
    wall = now_ns(CLOCK_MONOTONIC) - wall;
    return (struct copy_time){wall, now_ns(CLOCK_THREAD_CPUTIME_ID) - cpu};
}

static uint64_t submit(VkQueue queue, const VkCommandBuffer *commands, uint32_t count, VkFence fence)
{
    const VkSubmitInfo info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = count, .pCommandBuffers = commands};
    uint64_t start = now_ns(CLOCK_MONOTONIC);
    check(vkQueueSubmit(queue, 1, &info, fence), "submit transfer");
    return now_ns(CLOCK_MONOTONIC) - start;
}

static uint64_t complete(VkDevice device, VkFence fence)
{
    uint64_t start = now_ns(CLOCK_MONOTONIC);
    check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(5000000000)), "wait for transfer");
    return now_ns(CLOCK_MONOTONIC) - start;
}

static int run_upload(const char *device_name, const struct copy_case *cases, size_t case_count)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "UML upload measurement", .apiVersion = VK_API_VERSION_1_1};
    const VkInstanceCreateInfo instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app};
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "create instance");
    VkPhysicalDevice physical = select_device(instance, device_name);
    uint32_t family = graphics_family(physical);
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        printf("type\t%u\tflags=0x%x\theap=%u\n", i, props.memoryTypes[i].propertyFlags,
               props.memoryTypes[i].heapIndex);

    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info};
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "create device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    VkDeviceSize staging_size = 0;
    bool single_submit = false;
#ifdef CACHED_STAGING_COMPARISON
    single_submit = true;
#ifdef CACHED_STAGING_PROBE
    staging_size = CACHED_STAGING_PROBE == 2 ? VectorProbeAllocation : CachedProbeAllocation;
#else
    staging_size = DirectProbeAllocation;
#endif
#endif
    // Match DXVK 2.6.2's staging-buffer flags and usage.
    struct mapped_buffer staging = make_buffer(device, &props, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, staging_size, "staging");
    struct mapped_buffer readback = make_buffer(device, &props, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, "readback");
    const VkImageCreateInfo image_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {Width, Height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImage image;
    check(vkCreateImage(device, &image_info, NULL, &image), "create texture");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, image, &req);
    VkDeviceMemory image_memory = allocate(device, &props, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "texture");
    check(vkBindImageMemory(device, image, image_memory, 0), "bind texture");

    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family};
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "create command pool");
    const VkCommandBufferAllocateInfo commands_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2};
    VkCommandBuffer commands[2];
    check(vkAllocateCommandBuffers(device, &commands_info, commands), "allocate command buffers");
    record_commands(commands[0], commands[1], image, staging.buffer, readback.buffer);
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "create fence");

    size_t alignment = case_count > 1 ? Page : 64;
    unsigned char *source[2] = {aligned_alloc(alignment, Bytes), aligned_alloc(alignment, Bytes)};
    void *ram = aligned_alloc(alignment, Bytes);
    require(ram && source[0] && source[1], "allocate normal RAM");
    if (case_count > 1)
        require((uintptr_t)staging.data % Page == 0, "staging map is not guest-page aligned");
    for (size_t i = 0; i < Bytes; ++i) {
        source[0][i] = (unsigned char)(i ^ (i >> 8) ^ (i >> 16));
        source[1][i] = (unsigned char)~source[0][i];
    }
    printf("samples\twidth=%u\theight=%u\tbytes=%u\tper_round=%u\n", Width, Height, Bytes, Samples);
    printf("row%s\tround\tsample\tram_ns\tram_cpu_ns\tmapped_ns\tmapped_cpu_ns\tsubmit_ns\twait_ns\n",
           case_count > 1 ? "\tmethod" : "");
    unsigned verified = 0;
    for (unsigned round = 1; round <= Rounds; ++round) {
        for (int i = -Warmup; i < Samples; ++i) {
            unsigned iteration = i + Warmup;
            for (size_t order = 0; order < case_count; ++order) {
                const struct copy_case *test = &cases[(order + iteration + round) % case_count];
                const void *input = source[verified % 2];
                if (test->hot_page) {
                    // Seed the untouched pages and make the first page require a write.
                    memcpy(ram, input, Bytes);
                    memcpy(staging.data, input, Bytes);
                    memcpy(ram, source[(verified + 1) % 2], Page);
                    memcpy(staging.data, source[(verified + 1) % 2], Page);
                }
                copy_bytes = test->copy;
                struct copy_time ordinary, mapped;
                if ((iteration + order) % 2) {
                    ordinary = time_copy(ram, input);
                    mapped = time_copy(staging.data, input);
                } else {
                    mapped = time_copy(staging.data, input);
                    ordinary = time_copy(ram, input);
                }
                uint64_t submit_ns = submit(queue, commands, single_submit ? 2 : 1, fence);
                uint64_t wait_ns = complete(device, fence);
                check(vkResetFences(device, 1, &fence), "reset upload fence");
                if (!single_submit) {
                    submit(queue, &commands[1], 1, fence);
                    complete(device, fence);
                    check(vkResetFences(device, 1, &fence), "reset readback fence");
                }
                require(memcmp(ram, input, Bytes) == 0, "RAM data mismatch");
                require(memcmp(readback.data, input, Bytes) == 0, "GPU texture readback mismatch");
                ++verified;
                if (i >= 0) {
                    fputs("sample\t", stdout);
                    if (case_count > 1)
                        printf("%s\t", test->name);
                    printf("%u\t%d\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\n",
                           round, i + 1, ordinary.wall_ns, ordinary.cpu_ns, mapped.wall_ns, mapped.cpu_ns,
                           submit_ns, wait_ns);
                }
            }
        }
    }

    free(ram);
    free(source[1]);
    free(source[0]);
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyImage(device, image, NULL);
    vkFreeMemory(device, image_memory, NULL);
    release_buffer(device, readback);
    release_buffer(device, staging);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    printf("pass\tverified=%u\n", verified);
    return 0;
}

#ifndef VULKAN_UPLOAD_EMBEDDED
int main(int argc, char **argv)
{
    require(argc == 2, "usage: vulkan-upload DEVICE_NAME_SUBSTRING");
    const struct copy_case test = {"memcpy", memcpy, 0};
    return run_upload(argv[1], &test, 1);
}
#endif
