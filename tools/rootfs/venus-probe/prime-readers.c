// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <vulkan/vulkan.h>
#include <virtgpu_drm.h>
#include <xf86drm.h>
#include "virgl_hw.h"
#include "virgl_protocol.h"

#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

enum { Width = 64, Height = 64, Stride = Width * 4, Size = Stride * Height, Readers = 2, Frames = 64 };
static const uint32_t format = VIRGL_FORMAT_R8G8B8A8_UNORM;

static void require(bool ok, const char *step)
{
    if (!ok) {
        fprintf(stderr, "UML_PRIME_READERS_ERROR step=%s\n", step);
        exit(EXIT_FAILURE);
    }
}

struct reader {
    int drm;
    struct drm_virtgpu_resource_info source;
    struct drm_virtgpu_resource_create target;
    const volatile uint32_t *pixels;
};

static int submit(int drm, const uint32_t *words, uint32_t size, uint32_t *handles, uint32_t count)
{
    struct drm_virtgpu_execbuffer exec = {.size = size, .command = (uintptr_t)words,
        .num_bo_handles = count, .bo_handles = (uintptr_t)handles,
        .flags = VIRTGPU_EXECBUF_FENCE_FD_OUT, .fence_fd = -1};
    require(!drmIoctl(drm, DRM_IOCTL_VIRTGPU_EXECBUFFER, &exec) && exec.fence_fd >= 0, "virgl-submit");
    return exec.fence_fd;
}

static void wait_fence(int fd)
{
    struct pollfd pollfd = {.fd = fd, .events = POLLIN};
    require(poll(&pollfd, 1, 5000) == 1 && (pollfd.revents & POLLIN), "virgl-fence");
    close(fd);
}

static void open_reader(struct reader *r, int buffer)
{
    r->drm = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    require(r->drm >= 0, "virgl-node");
    r->target = (struct drm_virtgpu_resource_create){.target = 2, .format = format,
        .bind = VIRGL_BIND_RENDER_TARGET, .width = Width, .height = Height, .depth = 1,
        .array_size = 1, .size = Size, .stride = Stride};
    require(!drmIoctl(r->drm, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, &r->target), "virgl-target");
    struct drm_virtgpu_map map = {.handle = r->target.bo_handle};
    require(!drmIoctl(r->drm, DRM_IOCTL_VIRTGPU_MAP, &map), "virgl-map");
    r->pixels = mmap(NULL, Size, PROT_READ, MAP_SHARED, r->drm, map.offset);
    require(r->pixels != MAP_FAILED, "virgl-mmap");
    require(!drmPrimeFDToHandle(r->drm, buffer, &r->source.bo_handle) &&
        !drmIoctl(r->drm, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &r->source), "virgl-import");
    const uint32_t words[] = {
        VIRGL_CMD0(VIRGL_CCMD_PIPE_RESOURCE_SET_TYPE, 0, VIRGL_PIPE_RES_SET_TYPE_SIZE(1)),
        r->source.res_handle, format, VIRGL_BIND_SAMPLER_VIEW, Width, Height, 0, 0, 0, Stride, 0
    };
    wait_fence(submit(r->drm, words, sizeof(words), &r->source.bo_handle, 1));
}

static int copy_frame(struct reader *r)
{
    const uint32_t words[] = {
        VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0, VIRGL_CMD_RESOURCE_COPY_REGION_SIZE),
        r->target.res_handle, 0, 0, 0, 0, r->source.res_handle, 0, 0, 0, 0, Width, Height, 1
    };
    uint32_t handles[] = {r->source.bo_handle, r->target.bo_handle};
    return submit(r->drm, words, sizeof(words), handles, 2);
}

static void check_frame(const struct reader *r, uint32_t expected)
{
    struct drm_virtgpu_3d_transfer_from_host xfer = {.bo_handle = r->target.bo_handle,
        .box = {.w = Width, .h = Height, .d = 1}};
    struct drm_virtgpu_3d_wait wait = {.handle = r->target.bo_handle};
    require(!drmIoctl(r->drm, DRM_IOCTL_VIRTGPU_TRANSFER_FROM_HOST, &xfer) &&
        !drmIoctl(r->drm, DRM_IOCTL_VIRTGPU_WAIT, &wait), "virgl-readback");
    for (unsigned at = 0; at < Width * Height; ++at) {
        if (r->pixels[at] == expected)
            continue;
        fprintf(stderr, "UML_PRIME_READERS_PIXEL at=%u got=%08x expected=%08x\n", at, r->pixels[at], expected);
        exit(EXIT_FAILURE);
    }
}

int main(void)
{
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    const VkInstanceCreateInfo instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance;
    require(vkCreateInstance(&instance_info, NULL, &instance) == VK_SUCCESS, "venus-instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumerate = vkEnumeratePhysicalDevices(instance, &count, &physical);
    require(count && (enumerate == VK_SUCCESS || enumerate == VK_INCOMPLETE), "venus-device");
    VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
    vkGetPhysicalDeviceProperties2(physical, &properties);
    require(driver.driverID == VK_DRIVER_ID_MESA_VENUS, "venus-driver");

    float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
    const char *extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
        VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME};
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = sizeof(extensions) / sizeof(*extensions), .ppEnabledExtensionNames = extensions};
    VkDevice device;
    require(vkCreateDevice(physical, &device_info, NULL, &device) == VK_SUCCESS, "venus-logical-device");
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);

    const VkExternalMemoryHandleTypeFlagBits handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
    const VkExternalMemoryBufferCreateInfo external = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = handle_type};
    const VkBufferCreateInfo buffer_info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &external,
        .size = Size, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buffer;
    require(vkCreateBuffer(device, &buffer_info, NULL, &buffer) == VK_SUCCESS, "venus-buffer");
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    require(requirements.memoryTypeBits != 0, "venus-memory-type");
    const VkExportMemoryAllocateInfo export_info = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .handleTypes = handle_type};
    const VkMemoryAllocateInfo memory_info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &export_info,
        .allocationSize = requirements.size, .memoryTypeIndex = __builtin_ctz(requirements.memoryTypeBits)};
    VkDeviceMemory memory;
    require(vkAllocateMemory(device, &memory_info, NULL, &memory) == VK_SUCCESS &&
        vkBindBufferMemory(device, buffer, memory, 0) == VK_SUCCESS, "venus-buffer-memory");
    const PFN_vkGetMemoryFdKHR get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR");
    const VkMemoryGetFdInfoKHR fd_info = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
        .memory = memory, .handleType = handle_type};
    int shared = -1;
    require(get_fd && get_fd(device, &fd_info, &shared) == VK_SUCCESS && shared >= 0, "venus-dma-buf");

    struct reader readers[Readers] = {0};
    for (unsigned i = 0; i < Readers; ++i)
        open_reader(&readers[i], shared);
    require(readers[0].source.res_handle == readers[1].source.res_handle, "same-host-resource");
    close(shared);

    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = 0};
    VkCommandPool pool;
    require(vkCreateCommandPool(device, &pool_info, NULL, &pool) == VK_SUCCESS, "venus-command-pool");
    const VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    require(vkAllocateCommandBuffers(device, &cmd_info, &cmd) == VK_SUCCESS, "venus-command-buffer");
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    const VkSubmitInfo fill = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    const VkBufferMemoryBarrier acquire = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
        .dstQueueFamilyIndex = 0, .buffer = buffer, .size = VK_WHOLE_SIZE};
    const VkBufferMemoryBarrier release = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .srcQueueFamilyIndex = 0,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT, .buffer = buffer, .size = VK_WHOLE_SIZE};
    for (unsigned frame = 0; frame < Frames; ++frame) {
        const uint32_t color = 0xff000000u | (frame + 1) * 0x030201u;
        require(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS, "venus-begin-fill");
        if (frame)
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, NULL, 1, &acquire, 0, NULL);
        vkCmdFillBuffer(cmd, buffer, 0, Size, color);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, NULL, 1, &release, 0, NULL);
        require(vkEndCommandBuffer(cmd) == VK_SUCCESS && vkQueueSubmit(queue, 1, &fill, VK_NULL_HANDLE) == VK_SUCCESS &&
            vkQueueWaitIdle(queue) == VK_SUCCESS, "venus-fill");
        int fences[Readers];
        for (unsigned i = 0; i < Readers; ++i)
            fences[i] = copy_frame(&readers[i]);
        for (unsigned i = 0; i < Readers; ++i) {
            wait_fence(fences[i]);
            check_frame(&readers[i], color);
        }
    }
    printf("UML_PRIME_READERS=pass readers=%u frames=%u resource=%u targets=%u,%u\n", Readers, Frames,
        readers[0].source.res_handle, readers[0].target.res_handle, readers[1].target.res_handle);
    fflush(stdout);
    for (unsigned i = 0; i < Readers; ++i) {
        munmap((void *)readers[i].pixels, Size);
        close(readers[i].drm);
    }
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return EXIT_SUCCESS;
}
