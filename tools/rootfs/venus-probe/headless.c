// SPDX-License-Identifier: GPL-2.0-or-later
#ifdef UML_VENUS_WAYLAND
#define VK_USE_PLATFORM_WAYLAND_KHR
#include "../wayland-probe/window.h"
#elif defined(UML_VENUS_WIN32)
#define VK_USE_PLATFORM_WIN32_KHR
#include "../gpu-probe/win32-window.h"
#endif
#include <vulkan/vulkan.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef UML_VENUS_WAYLAND
#define WSI_LOG "UML_VENUS_WAYLAND"
enum { ColorFrames = 360, FlightSlots = 3 };
#elif defined(UML_VENUS_WIN32)
#define WSI_LOG "WINETONG_VULKAN"
enum { ColorFrames = 360, FlightSlots = 1 };
#else
#define WSI_LOG "UML_VENUS_HEADLESS"
enum { ColorFrames = 16, FlightSlots = 1 };
#endif

#ifdef UML_WAYLAND_SOAK_FRAMES
enum { Frames = UML_WAYLAND_SOAK_FRAMES, ProgressFrames = 600 };
_Static_assert(Frames % ColorFrames == 0, "The soak ends on the final color");
#else
enum { Frames = ColorFrames };
#endif

#define SYNC_TIMEOUT UINT64_C(5000000000)
_Static_assert(Frames % FlightSlots == 0, "The probe submits complete frame batches");

static void check(VkResult result, const char *step)
{
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        fprintf(stderr, WSI_LOG "_ERROR stage=%s result=%d\n", step, result);
        exit(EXIT_FAILURE);
    }
}

static int has_extension(const VkExtensionProperties *extensions, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(extensions[i].extensionName, name) == 0)
            return 1;
    }
    return 0;
}

static void report_device_extensions(VkPhysicalDevice physical)
{
    uint32_t count = 0;
    check(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL), "count-device-extensions");
    VkExtensionProperties *extensions = calloc(count, sizeof(*extensions));
    if (count && !extensions)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "allocate-device-extensions");
    check(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions), "list-device-extensions");
    printf(WSI_LOG "_CAPS swapchain=%d dma_buf=%d drm_modifier=%d foreign_queue=%d semaphore_fd=%d\n",
        has_extension(extensions, count, VK_KHR_SWAPCHAIN_EXTENSION_NAME),
        has_extension(extensions, count, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME),
        has_extension(extensions, count, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME),
        has_extension(extensions, count, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME),
        has_extension(extensions, count, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME));
    fflush(stdout);
    free(extensions);
}

#ifndef UML_VENUS_WIN32
static void check_wsi_modifier(VkPhysicalDevice physical, VkFormat format, VkImageUsageFlags usage)
{
    const VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifier = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
        .drmFormatModifier = 0, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    const VkPhysicalDeviceImageFormatInfo2 query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .pNext = &modifier,
        .format = format, .type = VK_IMAGE_TYPE_2D, .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
        .usage = usage, .flags = VK_IMAGE_CREATE_ALIAS_BIT};
    VkImageFormatProperties2 properties = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
    check(vkGetPhysicalDeviceImageFormatProperties2(physical, &query, &properties), "wsi-linear-modifier");
}
#endif

static void record_clear(VkCommandBuffer command, VkImage image, unsigned frame)
{
    check(vkResetCommandBuffer(command, 0), "reset-command-buffer");
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(vkBeginCommandBuffer(command, &begin), "begin-frame");
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = range};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &barrier);
    const VkClearColorValue color = {.float32 = {(frame % ColorFrames) / (float)(ColorFrames - 1), 0.5f, 0.25f, 1.0f}};
    vkCmdClearColorImage(command, image, barrier.newLayout, &color, 1, &range);
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, NULL, 0, NULL, 1, &barrier);
    check(vkEndCommandBuffer(command), "end-frame");
}

int main(int argc, char **argv)
{
#ifdef UML_VENUS_WAYLAND
    const bool windowed = argc == 2 && !strcmp(argv[1], "--windowed");
    if (argc != 1 && !windowed)
        return EXIT_FAILURE;
    const int window_size = 1;
    const VkExtent2D preferred_extent = windowed ? (VkExtent2D){320, 240} : (VkExtent2D){640, 480};
    const char *instance_ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
#elif defined(UML_VENUS_WIN32)
    (void)argv;
    if (argc != 1)
        return EXIT_FAILURE;
    const int window_size = 1;
    const VkExtent2D preferred_extent = {640, 480};
    const char *instance_ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
#else
    const int window_size = argc == 2 && !strcmp(argv[1], "--window-size");
    if (argc != 1 && !window_size)
        return EXIT_FAILURE;
    const char *instance_ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME};
    const VkExtent2D preferred_extent = {640, 480};
#endif
    const VkApplicationInfo info = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = WSI_LOG, .apiVersion = VK_API_VERSION_1_2};
    const VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &info, .enabledExtensionCount = 2, .ppEnabledExtensionNames = instance_ext};
    VkInstance instance;
    check(vkCreateInstance(&create, NULL, &instance), "create-instance");

    VkSurfaceKHR surface;
#ifdef UML_VENUS_WAYLAND
    struct wl_display *display = wl_display_connect(NULL);
    struct wl_surface *window = display ? create_wayland_window(display, "UML Venus Wayland", !windowed) : NULL;
    if (!window)
        check(VK_ERROR_INITIALIZATION_FAILED, "create-wayland-window");
    const VkWaylandSurfaceCreateInfoKHR surface_info = {.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
        .display = display, .surface = window};
    check(vkCreateWaylandSurfaceKHR(instance, &surface_info, NULL, &surface), "create-surface");
#elif defined(UML_VENUS_WIN32)
    HWND window = create_win32_window(L"WineTong Vulkan probe", preferred_extent.width, preferred_extent.height);
    if (!window)
        check(VK_ERROR_INITIALIZATION_FAILED, "create-win32-window");
    const VkWin32SurfaceCreateInfoKHR surface_info = {.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
        .hinstance = GetModuleHandleW(NULL), .hwnd = window};
    check(vkCreateWin32SurfaceKHR(instance, &surface_info, NULL, &surface), "create-surface");
#else
    PFN_vkCreateHeadlessSurfaceEXT create_surface = (PFN_vkCreateHeadlessSurfaceEXT)
        vkGetInstanceProcAddr(instance, "vkCreateHeadlessSurfaceEXT");
    if (!create_surface)
        check(VK_ERROR_EXTENSION_NOT_PRESENT, "headless-surface-entry");
    const VkHeadlessSurfaceCreateInfoEXT surface_info = {.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    check(create_surface(instance, &surface_info, NULL, &surface), "create-surface");
#endif

    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumerate = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if (enumerate != VK_INCOMPLETE)
        check(enumerate, "enumerate-physical-device");
    if (!count)
        check(VK_ERROR_INITIALIZATION_FAILED, "select-physical-device");
#ifdef UML_VENUS_WIN32
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf(WSI_LOG "_DEVICE bits=%zu name=%s\n", 8 * sizeof(void *), properties.deviceName);
    fflush(stdout);
    if (!strstr(properties.deviceName, "Venus"))
        check(VK_ERROR_INCOMPATIBLE_DRIVER, "venus-device");
#endif
    report_device_extensions(physical);

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));
    if (!queues)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "allocate-queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t family = 0;
    for (; family < count; ++family) {
        VkBool32 present = VK_FALSE;
        check(vkGetPhysicalDeviceSurfaceSupportKHR(physical, family, surface, &present), "surface-support");
        if (present && (queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            break;
    }
    free(queues);
    if (family == count)
        check(VK_ERROR_FEATURE_NOT_PRESENT, "find-present-queue");

    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    const char *device_ext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = device_ext};
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "create-device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    VkSurfaceCapabilitiesKHR caps;
    check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps), "surface-capabilities");
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        (window_size ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0);
    if ((caps.supportedUsageFlags & usage) != usage || !caps.supportedCompositeAlpha)
        check(VK_ERROR_FEATURE_NOT_PRESENT, "surface-usage");
    count = 0;
    check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, NULL), "count-surface-formats");
    if (!count)
        check(VK_ERROR_FORMAT_NOT_SUPPORTED, "select-surface-format");
    VkSurfaceFormatKHR *formats = calloc(count, sizeof(*formats));
    if (!formats)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "allocate-surface-formats");
    check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, formats), "surface-formats");
    const VkFormat desired = window_size ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    VkSurfaceFormatKHR format = {.format = VK_FORMAT_UNDEFINED};
    for (uint32_t i = 0; i < count; ++i) {
        if (formats[i].format == desired && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            format = formats[i];
            break;
        }
    }
    free(formats);
    if (format.format == VK_FORMAT_UNDEFINED)
        check(VK_ERROR_FORMAT_NOT_SUPPORTED, "surface-format");
#ifndef UML_VENUS_WIN32
    check_wsi_modifier(physical, format.format, usage);
#endif
    const VkExtent2D extent = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent :
        window_size ? preferred_extent : caps.minImageExtent;
    // Keep enough images for FlightSlots acquisitions before handing a batch to WSI.
    const uint32_t requested_images = caps.minImageCount + (FlightSlots - 1);
    if (caps.maxImageCount && requested_images > caps.maxImageCount)
        check(VK_ERROR_FEATURE_NOT_PRESENT, "swapchain-image-count");
    const VkSwapchainCreateInfoKHR swap_info = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = surface, .minImageCount = requested_images,
        .imageFormat = format.format, .imageColorSpace = format.colorSpace,
        .imageExtent = extent, .imageArrayLayers = 1, .imageUsage = usage,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
        .compositeAlpha = caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
    VkSwapchainKHR swapchain;
    check(vkCreateSwapchainKHR(device, &swap_info, NULL, &swapchain), "create-swapchain");
    count = 0;
    check(vkGetSwapchainImagesKHR(device, swapchain, &count, NULL), "count-swapchain-images");
    VkImage *images = calloc(count, sizeof(*images));
    if (!count || !images)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "allocate-swapchain-images");
    check(vkGetSwapchainImagesKHR(device, swapchain, &count, images), "get-swapchain-images");

    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "create-command-pool");
    const VkCommandBufferAllocateInfo cmd_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = FlightSlots};
    VkCommandBuffer commands[FlightSlots];
    check(vkAllocateCommandBuffers(device, &cmd_info, commands), "allocate-command-buffers");

    const VkSemaphoreCreateInfo sem_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkSemaphore available[FlightSlots];
    VkFence submitted[FlightSlots];
    for (unsigned slot = 0; slot < FlightSlots; ++slot) {
        check(vkCreateSemaphore(device, &sem_info, NULL, &available[slot]), "create-acquire-semaphore");
        check(vkCreateFence(device, &fence_info, NULL, &submitted[slot]), "create-submit-fence");
    }
    // The next acquire of each image orders reuse of its present wait semaphore.
    VkSemaphore *finished = calloc(count, sizeof(*finished));
    if (!finished)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "allocate-present-semaphores");
    for (uint32_t i = 0; i < count; ++i)
        check(vkCreateSemaphore(device, &sem_info, NULL, &finished[i]), "create-present-semaphore");

    unsigned max_pending = 0;
    for (unsigned frame = 0; frame < Frames; frame += FlightSlots) {
#ifdef UML_VENUS_WIN32
        if (!dispatch_win32_window())
            check(VK_ERROR_SURFACE_LOST_KHR, "window-closed");
#endif
        uint32_t indices[FlightSlots];
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        for (unsigned slot = 0; slot < FlightSlots; ++slot) {
            check(vkWaitForFences(device, 1, &submitted[slot], VK_TRUE, SYNC_TIMEOUT), "wait-submit-slot");
            check(vkResetFences(device, 1, &submitted[slot]), "reset-submit-fence");
            uint32_t *index = &indices[slot];
            check(vkAcquireNextImageKHR(device, swapchain, SYNC_TIMEOUT, available[slot], VK_NULL_HANDLE, index),
                "acquire-next-image");
            record_clear(commands[slot], images[*index], frame + slot);
            const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1,
                .pWaitSemaphores = &available[slot], .pWaitDstStageMask = &stage,
                .commandBufferCount = 1, .pCommandBuffers = &commands[slot],
                .signalSemaphoreCount = 1, .pSignalSemaphores = &finished[*index]};
            check(vkQueueSubmit(queue, 1, &submit, submitted[slot]), "submit-frame");
        }
        unsigned pending = 0;
        for (unsigned slot = 0; slot < FlightSlots; ++slot) {
            const VkResult status = vkGetFenceStatus(device, submitted[slot]);
            if (status == VK_NOT_READY)
                ++pending;
            else
                check(status, "submit-fence-status");
        }
        if (pending > max_pending)
            max_pending = pending;
        for (unsigned slot = 0; slot < FlightSlots; ++slot) {
            const VkPresentInfoKHR present = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                .waitSemaphoreCount = 1, .pWaitSemaphores = &finished[indices[slot]],
                .swapchainCount = 1, .pSwapchains = &swapchain, .pImageIndices = &indices[slot]};
            check(vkQueuePresentKHR(queue, &present), "present-frame");
        }
#ifdef UML_VENUS_WIN32
        Sleep(25);
#endif
#ifdef UML_WAYLAND_SOAK_FRAMES
        if ((frame + FlightSlots) % ProgressFrames == 0) {
            printf(WSI_LOG "_PROGRESS=%u pending=%u\n", frame + FlightSlots, max_pending);
            fflush(stdout);
        }
#endif
    }
    check(vkDeviceWaitIdle(device), "retire-swapchain");

#ifdef UML_VENUS_WAYLAND
    // Leave the final swapchain image on the screen for the display check.
    printf(WSI_LOG "_FRAMES=%u extent=%ux%u format=%u usage=0x%x batch=%u pending=%u images=%u\n",
        Frames, extent.width, extent.height, (unsigned)format.format, usage, FlightSlots, max_pending, count);
    fflush(stdout);
    dispatch_wayland_window(display);
#endif
    for (uint32_t i = 0; i < count; ++i)
        vkDestroySemaphore(device, finished[i], NULL);
    free(finished);
    for (unsigned slot = 0; slot < FlightSlots; ++slot) {
        vkDestroyFence(device, submitted[slot], NULL);
        vkDestroySemaphore(device, available[slot], NULL);
    }
    vkDestroyCommandPool(device, pool, NULL);
    free(images);
    vkDestroySwapchainKHR(device, swapchain, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroySurfaceKHR(instance, surface, NULL);
    vkDestroyInstance(instance, NULL);
#ifdef UML_VENUS_WAYLAND
    wl_display_disconnect(display);
#else
#ifdef UML_VENUS_WIN32
    DestroyWindow(window);
#endif
    printf(WSI_LOG "_FRAMES=%u extent=%ux%u format=%u usage=0x%x\n",
        Frames, extent.width, extent.height, (unsigned)format.format, usage);
#endif
    return EXIT_SUCCESS;
}
