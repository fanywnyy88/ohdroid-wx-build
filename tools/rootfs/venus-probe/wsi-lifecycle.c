// SPDX-License-Identifier: GPL-2.0-or-later
#define _POSIX_C_SOURCE 200809L
#ifdef UML_WSI_WAYLAND
#define VK_USE_PLATFORM_WAYLAND_KHR
#include "../wayland-probe/window.h"
#else
#define VK_USE_PLATFORM_XCB_KHR
#include <xcb/xcb.h>
#endif
#include <vulkan/vulkan.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WAIT_NS UINT64_C(5000000000)
enum { Slots = 2, Rounds = 10, PhaseMs = 2500 };
static const VkExtent2D small = {384, 256};
static bool recovery;
#ifdef UML_WSI_WAYLAND
static const char platform[] = "wayland";
static const char wsi_extension[] = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
static struct wl_display *display;
#else
static const char platform[] = "xcb";
static const char wsi_extension[] = VK_KHR_XCB_SURFACE_EXTENSION_NAME;
static xcb_connection_t *display;
static xcb_screen_t *screen;
static xcb_window_t window;
#endif

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static VkCommandBuffer commands[Slots];
static VkFence submitted[Slots];
static VkSemaphore available[Slots];

struct Swapchain {
    VkSwapchainKHR handle;
    VkExtent2D extent;
    uint32_t count;
    VkImage *images;
    VkSemaphore *ready;
};

static void check(VkResult result, const char *step)
{
    if (result == VK_SUCCESS)
        return;
    fprintf(stderr, "UML_WSI_LIFECYCLE_ERROR wsi=%s step=%s result=%d\n", platform, step, result);
    exit(EXIT_FAILURE);
}

static uint64_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static VkSurfaceKHR open_surface(void)
{
    VkSurfaceKHR surface;
#ifdef UML_WSI_WAYLAND
    struct wl_surface *window = create_wayland_window(display, "UML Vulkan Lifecycle", false);
    if (!window)
        check(VK_ERROR_SURFACE_LOST_KHR, "wayland-window");
    const VkWaylandSurfaceCreateInfoKHR info = {.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
        .display = display, .surface = window};
    check(vkCreateWaylandSurfaceKHR(instance, &info, NULL, &surface), "wayland-surface");
#else
    window = xcb_generate_id(display);
    const uint32_t events = XCB_EVENT_MASK_STRUCTURE_NOTIFY;
    xcb_void_cookie_t create = xcb_create_window_checked(display, XCB_COPY_FROM_PARENT, window,
        screen->root, 80, 100, small.width, small.height, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
        screen->root_visual, XCB_CW_EVENT_MASK, &events);
    xcb_generic_error_t *error = xcb_request_check(display, create);
    if (error)
        check(VK_ERROR_SURFACE_LOST_KHR, "xcb-window");
    const char title[] = "UML Vulkan Lifecycle";
    xcb_change_property(display, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME,
        XCB_ATOM_STRING, 8, sizeof(title) - 1, title);
    xcb_map_window(display, window);
    xcb_flush(display);
    const VkXcbSurfaceCreateInfoKHR info = {.sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
        .connection = display, .window = window};
    check(vkCreateXcbSurfaceKHR(instance, &info, NULL, &surface), "xcb-surface");
#endif
    return surface;
}

static VkExtent2D change_extent(bool enlarged)
{
    VkExtent2D extent = small;
#ifdef UML_WSI_WAYLAND
    if (!resize_wayland_window(display, enlarged, &extent.width, &extent.height))
        check(VK_ERROR_SURFACE_LOST_KHR, "wayland-configure");
#else
    if (enlarged)
        extent = (VkExtent2D){672, 432};
    const uint32_t size[] = {extent.width, extent.height};
    xcb_configure_window(display, window, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, size);
    const uint64_t deadline = now_ms() + 3000;
    do {
        xcb_get_geometry_reply_t *geometry = xcb_get_geometry_reply(display, xcb_get_geometry(display, window), NULL);
        if (!geometry)
            check(VK_ERROR_SURFACE_LOST_KHR, "xcb-geometry");
        const bool configured = geometry->width == extent.width && geometry->height == extent.height;
        free(geometry);
        if (configured)
            return extent;
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    } while (now_ms() < deadline);
    check(VK_ERROR_OUT_OF_DATE_KHR, "xcb-configure");
#endif
    return extent;
}

static void open_renderer(VkSurfaceKHR surface)
{
    uint32_t count = 1;
    VkResult enumerate = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if (enumerate != VK_INCOMPLETE)
        check(enumerate, "physical-device");
    if (!count)
        check(VK_ERROR_INITIALIZATION_FAILED, "select-device");
    VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
    vkGetPhysicalDeviceProperties2(physical, &properties);
    if (driver.driverID != VK_DRIVER_ID_MESA_VENUS)
        check(VK_ERROR_INCOMPATIBLE_DRIVER, "require-venus");
    printf("UML_WSI_LIFECYCLE_DEVICE wsi=%s name=%s\n", platform, properties.properties.deviceName);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    if (!families)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    for (; family < count; ++family) {
        VkBool32 present;
        check(vkGetPhysicalDeviceSurfaceSupportKHR(physical, family, surface, &present), "present-support");
        if (present && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            break;
    }
    free(families);
    if (family == count)
        check(VK_ERROR_FEATURE_NOT_PRESENT, "select-queue");
    const float priority = 1;
    const char *extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info, .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = extensions};
    check(vkCreateDevice(physical, &info, NULL, &device), "logical-device");
    vkGetDeviceQueue(device, family, 0, &queue);
    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "command-pool");
    const VkCommandBufferAllocateInfo cmd = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = Slots};
    check(vkAllocateCommandBuffers(device, &cmd, commands), "commands");
    const VkSemaphoreCreateInfo semaphore = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    const VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    for (unsigned i = 0; i < Slots; ++i) {
        check(vkCreateSemaphore(device, &semaphore, NULL, &available[i]), "acquire-semaphore");
        check(vkCreateFence(device, &fence, NULL, &submitted[i]), "submit-fence");
    }
}

static void close_swapchain(struct Swapchain *swap)
{
    if (!swap->handle)
        return;
    for (uint32_t i = 0; i < swap->count; ++i)
        vkDestroySemaphore(device, swap->ready[i], NULL);
    vkDestroySwapchainKHR(device, swap->handle, NULL);
    free(swap->images);
    free(swap->ready);
    *swap = (struct Swapchain){0};
}

static void replace_swapchain(struct Swapchain *swap, VkSurfaceKHR surface, VkExtent2D requested,
    struct Swapchain *retired)
{
    VkSurfaceCapabilitiesKHR caps;
    check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps), "surface-capabilities");
    const VkExtent2D extent = caps.currentExtent.width == UINT32_MAX ? requested : caps.currentExtent;
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const uint32_t image_count = caps.minImageCount + Slots - 1;
    if ((caps.supportedUsageFlags & usage) != usage || !caps.supportedCompositeAlpha ||
        (caps.maxImageCount && caps.maxImageCount < image_count))
        check(VK_ERROR_FEATURE_NOT_PRESENT, "swapchain-capabilities");
    if (extent.width < caps.minImageExtent.width || extent.height < caps.minImageExtent.height ||
        extent.width > caps.maxImageExtent.width || extent.height > caps.maxImageExtent.height)
        check(VK_ERROR_OUT_OF_DATE_KHR, "swapchain-extent");
    const VkSwapchainCreateInfoKHR info = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = surface, .minImageCount = image_count, .imageFormat = VK_FORMAT_B8G8R8A8_UNORM,
        .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, .imageExtent = extent, .imageArrayLayers = 1,
        .imageUsage = usage, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
        .compositeAlpha = caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE, .oldSwapchain = swap->handle};
    struct Swapchain next = {.extent = extent};
    check(vkDeviceWaitIdle(device), "retire-frames");
    check(vkCreateSwapchainKHR(device, &info, NULL, &next.handle), "swapchain");
    if (retired)
        *retired = *swap;
    else
        close_swapchain(swap);
    check(vkGetSwapchainImagesKHR(device, next.handle, &next.count, NULL), "count-images");
    next.images = calloc(next.count, sizeof(*next.images));
    next.ready = calloc(next.count, sizeof(*next.ready));
    if (!next.images || !next.ready || next.count < Slots)
        check(VK_ERROR_OUT_OF_HOST_MEMORY, "swapchain-images");
    check(vkGetSwapchainImagesKHR(device, next.handle, &next.count, next.images), "swapchain-images");
    const VkSemaphoreCreateInfo semaphore = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < next.count; ++i)
        check(vkCreateSemaphore(device, &semaphore, NULL, &next.ready[i]), "present-semaphore");
    *swap = next;
}

static void submit_clear(const struct Swapchain *swap, unsigned slot, uint32_t index, uint32_t rgb)
{
    VkCommandBuffer cmd = commands[slot];
    check(vkResetCommandBuffer(cmd, 0), "reset-command");
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(vkBeginCommandBuffer(cmd, &begin), "begin-clear");
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = swap->images[index], .subresourceRange = all};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &barrier);
    const VkClearColorValue color = {.float32 = {(rgb >> 16) / 255.0f, ((rgb >> 8) & 255) / 255.0f,
        (rgb & 255) / 255.0f, 1.0f}};
    vkCmdClearColorImage(cmd, barrier.image, barrier.newLayout, &color, 1, &all);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, NULL, 0, NULL, 1, &barrier);
    check(vkEndCommandBuffer(cmd), "end-clear");
    check(vkResetFences(device, 1, &submitted[slot]), "reset-fence");
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1,
        .pWaitSemaphores = &available[slot], .pWaitDstStageMask = &stage, .commandBufferCount = 1,
        .pCommandBuffers = &cmd, .signalSemaphoreCount = 1, .pSignalSemaphores = &swap->ready[index]};
    check(vkQueueSubmit(queue, 1, &submit, submitted[slot]), "submit");
}

static bool swapchain_result(VkResult result, const char *op, bool record_success)
{
    if (record_success || result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR)
        printf("UML_WSI_LIFECYCLE_STATUS wsi=%s op=%s result=%d\n", platform, op, result);
    if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR)
        return result == VK_SUBOPTIMAL_KHR;
    check(result, op);
    return true;
}

static bool acquire_frame(const struct Swapchain *swap, unsigned slot, uint32_t *index, bool report)
{
    check(vkWaitForFences(device, 1, &submitted[slot], VK_TRUE, WAIT_NS), "wait-submit");
    const VkResult result = vkAcquireNextImageKHR(device, swap->handle, WAIT_NS, available[slot],
        VK_NULL_HANDLE, index);
    return swapchain_result(result, "acquire", report);
}

static VkResult present_frame(const struct Swapchain *swap, uint32_t index)
{
    const VkPresentInfoKHR present = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
        .pWaitSemaphores = &swap->ready[index], .swapchainCount = 1, .pSwapchains = &swap->handle,
        .pImageIndices = &index};
    return vkQueuePresentKHR(queue, &present);
}

static bool draw_batch(const struct Swapchain *swap, unsigned slots, uint32_t rgb, unsigned *frames,
    unsigned *max_pending)
{
    uint32_t indices[Slots];
    unsigned queued = 0, pending = 0;
    for (; queued < slots; ++queued) {
        if (!acquire_frame(swap, queued, &indices[queued], slots == 1))
            break;
        submit_clear(swap, queued, indices[queued], rgb);
    }
    for (unsigned slot = 0; slot < queued; ++slot) {
        const VkResult status = vkGetFenceStatus(device, submitted[slot]);
        if (status == VK_NOT_READY)
            ++pending;
        else
            check(status, "fence-status");
    }
    if (pending > *max_pending)
        *max_pending = pending;
    bool current = queued == slots;
    for (unsigned slot = 0; slot < queued; ++slot) {
        if (swapchain_result(present_frame(swap, indices[slot]), "present", slots == 1))
            ++*frames;
        else
            current = false;
    }
    return current;
}

static void hold_for_capture(void)
{
    nanosleep(&(struct timespec){.tv_sec = 2}, NULL);
}

static void show_recovery_frame(struct Swapchain *swap, VkSurfaceKHR surface, VkExtent2D extent,
    unsigned round, unsigned phase, unsigned *max_pending)
{
    const uint32_t old_rgb = 0x14c3ad;
    const uint32_t first_rgb = phase == 2 ? 0xc336b5 : 0x91bb34;
    unsigned accepted = 0;
    printf("UML_WSI_LIFECYCLE_TRY_OLD wsi=%s round=%u phase=%u extent=%ux%u requested=%ux%u\n",
        platform, round, phase, swap->extent.width, swap->extent.height, extent.width, extent.height);
    struct Swapchain retired = {0};
#ifdef UML_WSI_WAYLAND
    uint32_t held_index;
    // Both chains must fit the acknowledged configure even if presentation of
    // an already-acquired image from the retired chain is accepted.
    replace_swapchain(swap, surface, extent, NULL);
    if (acquire_frame(swap, 0, &held_index, false)) {
        submit_clear(swap, 0, held_index, old_rgb);
        replace_swapchain(swap, surface, extent, &retired);
        const VkResult result = present_frame(&retired, held_index);
        printf("UML_WSI_LIFECYCLE_RETIRED wsi=%s round=%u phase=%u result=%d\n", platform, round, phase, result);
        swapchain_result(result, "present-retired", false);
    }
#else
    const bool compatible = draw_batch(swap, 1, old_rgb, &accepted, max_pending);
    printf("UML_WSI_LIFECYCLE_OLD wsi=%s round=%u phase=%u accepted=%u rgb=%06x\n",
        platform, round, phase, accepted, old_rgb);
    if (compatible)
        hold_for_capture();
    replace_swapchain(swap, surface, extent, NULL);
#endif

    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (attempt)
            replace_swapchain(swap, surface, extent, NULL);
        accepted = 0;
        if (draw_batch(swap, 1, first_rgb, &accepted, max_pending)) {
            printf("UML_WSI_LIFECYCLE_FIRST wsi=%s round=%u phase=%u extent=%ux%u rgb=%06x frames=1\n",
                platform, round, phase, swap->extent.width, swap->extent.height, first_rgb);
            hold_for_capture();
            if (retired.handle) {
                check(vkDeviceWaitIdle(device), "drain-retired");
                close_swapchain(&retired);
            }
            return;
        }
    }
    check(VK_ERROR_OUT_OF_DATE_KHR, "first-recovery-frame");
}

static void show_phase(struct Swapchain *swap, VkSurfaceKHR surface, VkExtent2D extent,
    unsigned round, unsigned phase, uint32_t rgb, unsigned *max_pending)
{
    if (recovery && swap->handle)
        show_recovery_frame(swap, surface, extent, round, phase, max_pending);
    else
        replace_swapchain(swap, surface, extent, NULL);
    unsigned frames = 0, rebuilds = 0;
    bool reported = false;
    const uint64_t deadline = now_ms() + PhaseMs;
    do {
        if (!draw_batch(swap, Slots, rgb, &frames, max_pending)) {
            if (++rebuilds > 3)
                check(VK_ERROR_OUT_OF_DATE_KHR, "repeated-rebuild");
            replace_swapchain(swap, surface, extent, NULL);
            continue;
        }
        if (!reported) {
            printf("UML_WSI_LIFECYCLE_FRAME wsi=%s round=%u phase=%u extent=%ux%u rgb=%06x frames=%u\n",
                platform, round, phase, swap->extent.width, swap->extent.height, rgb, frames);
            reported = true;
        }
    } while (now_ms() < deadline || frames < 4);
    printf("UML_WSI_LIFECYCLE_PHASE_DONE wsi=%s round=%u phase=%u frames=%u rebuilds=%u\n",
        platform, round, phase, frames, rebuilds);
}

int main(int argc, char **argv)
{
    recovery = argc == 2 && !strcmp(argv[1], "--recovery");
    if (argc != 1 && !recovery) {
        fprintf(stderr, "usage: %s [--recovery]\n", argv[0]);
        return EXIT_FAILURE;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
#ifdef UML_WSI_WAYLAND
    display = wl_display_connect(NULL);
    if (!display)
        check(VK_ERROR_SURFACE_LOST_KHR, "wayland-connect");
#else
    int screen_index;
    display = xcb_connect(NULL, &screen_index);
    if (xcb_connection_has_error(display))
        check(VK_ERROR_SURFACE_LOST_KHR, "xcb-connect");
    xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(display));
    for (int i = 0; i < screen_index && screens.rem; ++i)
        xcb_screen_next(&screens);
    screen = screens.data;
#endif
    const char *extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, wsi_extension};
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "UML WSI lifecycle", .apiVersion = VK_API_VERSION_1_2};
    const VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app, .enabledExtensionCount = 2, .ppEnabledExtensionNames = extensions};
    check(vkCreateInstance(&info, NULL, &instance), "instance");
    unsigned max_pending = 0;
    const unsigned rounds = recovery ? 2 : Rounds;
    for (unsigned round = 1; round <= rounds; ++round) {
        const VkSurfaceKHR surface = open_surface();
        if (round == 1)
            open_renderer(surface);
        struct Swapchain swap = {0};
        show_phase(&swap, surface, small, round, 1, 0x287b98 + round * 0x030100, &max_pending);
        const VkExtent2D initial = swap.extent;
        const VkExtent2D enlarged = change_extent(true);
        show_phase(&swap, surface, enlarged, round, 2, 0x9b4b1e + round * 0x010002, &max_pending);
        if (swap.extent.width <= initial.width || swap.extent.height <= initial.height)
            check(VK_ERROR_OUT_OF_DATE_KHR, "extent-did-not-grow");
        const VkExtent2D restored = change_extent(false);
        show_phase(&swap, surface, restored, round, 3, 0x574b95 + round * 0x000201, &max_pending);
        if (swap.extent.width != initial.width || swap.extent.height != initial.height)
            check(VK_ERROR_OUT_OF_DATE_KHR, "extent-did-not-restore");
        check(vkDeviceWaitIdle(device), "drain-window");
        close_swapchain(&swap);
        vkDestroySurfaceKHR(instance, surface, NULL);
#ifdef UML_WSI_WAYLAND
        destroy_wayland_window();
        if (wl_display_roundtrip(display) < 0)
            check(VK_ERROR_SURFACE_LOST_KHR, "destroy-wayland-window");
#else
        xcb_destroy_window(display, window);
        xcb_flush(display);
#endif
        printf("UML_WSI_LIFECYCLE_ROUND wsi=%s round=%u pending=%u\n", platform, round, max_pending);
    }
    for (unsigned i = 0; i < Slots; ++i) {
        vkDestroyFence(device, submitted[i], NULL);
        vkDestroySemaphore(device, available[i], NULL);
    }
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
#ifdef UML_WSI_WAYLAND
    wl_display_disconnect(display);
#else
    xcb_disconnect(display);
#endif
    printf("UML_WSI_LIFECYCLE_DONE wsi=%s rounds=%u pending=%u\n", platform, rounds, max_pending);
    return EXIT_SUCCESS;
}
