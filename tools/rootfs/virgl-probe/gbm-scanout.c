// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "../gpu-probe/kms_scanout.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <virtgpu_drm.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#ifdef UML_GBM_EXPLICIT_FENCE
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <vulkan/vulkan.h>
#endif

enum { Width = 640, Height = 480, Frames = 120 };
enum { CanvasWidth = 768, CanvasHeight = 576, CropX = 48, CropY = 32 };

static void require(bool condition, const char *operation)
{
    if (!condition) {
        fprintf(stderr, "UML_VIRGL_GBM_ERROR stage=%s errno=%d egl=0x%x gl=0x%x\n",
            operation, errno, eglGetError(), glGetError());
        exit(EXIT_FAILURE);
    }
}

static EGLConfig window_config(EGLDisplay display)
{
    const EGLint attributes[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE
    };
    EGLConfig configs[64];
    EGLint count;
    require(eglChooseConfig(display, attributes, configs, 64, &count) && count, "choose-config");
    for (int i = 0; i < count; ++i) {
        EGLint visual;
        if (eglGetConfigAttrib(display, configs[i], EGL_NATIVE_VISUAL_ID, &visual) &&
                visual == GBM_FORMAT_XRGB8888)
            return configs[i];
    }
    require(false, "xrgb-visual");
    return NULL;
}

static void render(unsigned frame, unsigned height, unsigned x, unsigned y)
{
    const float colors[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}};
    if (height != Height) {
        glClearColor(1, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glEnable(GL_SCISSOR_TEST);
    for (unsigned i = 0; i < 4; ++i) {
        const float *color = colors[(i + frame + 1) % 4];
        glScissor(x + i % 2 * Width / 2, height - y - Height + (1 - i / 2) * Height / 2,
            Width / 2, Height / 2);
        glClearColor(color[0], color[1], color[2], 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glDisable(GL_SCISSOR_TEST);
    require(glGetError() == GL_NO_ERROR, "render");
}

static uint32_t framebuffer(int fd, struct gbm_bo *bo, uint32_t *resource)
{
    const uint32_t handles[4] = {gbm_bo_get_handle(bo).u32};
    const uint32_t pitches[4] = {gbm_bo_get_stride(bo)};
    const uint32_t offsets[4] = {gbm_bo_get_offset(bo, 0)};
    struct drm_virtgpu_resource_info info = {.bo_handle = handles[0]};
    require(drmIoctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &info) == 0 && info.res_handle,
        "virtio-resource");
    *resource = info.res_handle;
    uint32_t id = 0;
    require(drmModeAddFB2(fd, gbm_bo_get_width(bo), gbm_bo_get_height(bo), gbm_bo_get_format(bo),
        handles, pitches, offsets, &id, 0) == 0, "add-framebuffer");
    return id;
}

static void page_flip(int fd, unsigned sequence, unsigned seconds, unsigned microseconds, void *data)
{
    (void)fd;
    (void)sequence;
    (void)seconds;
    (void)microseconds;
    *(bool *)data = true;
}

static void wait_for_flip(int fd, uint32_t crtc, uint32_t framebuffer)
{
    bool flipped = false;
    require(drmModePageFlip(fd, crtc, framebuffer, DRM_MODE_PAGE_FLIP_EVENT, &flipped) == 0, "page-flip");
    drmEventContext context = {.version = 2, .page_flip_handler = page_flip};
    while (!flipped) {
        struct pollfd event = {fd, POLLIN, 0};
        const int result = poll(&event, 1, 5000);
        if (result < 0 && errno == EINTR)
            continue;
        require(result == 1 && event.revents == POLLIN, "wait-page-flip");
        require(drmHandleEvent(fd, &context) == 0, "dispatch-page-flip");
    }
}

#ifdef UML_GBM_EXPLICIT_FENCE
struct producer_gate {
    VkInstance instance;
    VkDevice device;
    VkQueue queue;
    VkSemaphore timeline;
    VkFence fence;
    PFN_vkGetFenceFdKHR export_fence;
    uint64_t value;
};

static struct producer_gate create_gate(EGLDisplay display)
{
    const char *extensions = eglQueryString(display, EGL_EXTENSIONS);
    require(extensions && strstr(extensions, "EGL_ANDROID_native_fence_sync"), "egl-native-fence");
    struct producer_gate gate = {0};
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    const VkInstanceCreateInfo instance = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    require(vkCreateInstance(&instance, NULL, &gate.instance) == VK_SUCCESS, "gate-instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumerate = vkEnumeratePhysicalDevices(gate.instance, &count, &physical);
    require(count && (enumerate == VK_SUCCESS || enumerate == VK_INCOMPLETE), "gate-physical-device");
    VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
    vkGetPhysicalDeviceProperties2(physical, &properties);
    require(driver.driverID == VK_DRIVER_ID_MESA_VENUS, "gate-venus-driver");
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
    const VkPhysicalDeviceTimelineSemaphoreFeatures feature = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, .timelineSemaphore = VK_TRUE};
    const char *fence_extension = VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME;
    const VkDeviceCreateInfo device = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &feature,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &fence_extension};
    require(vkCreateDevice(physical, &device, NULL, &gate.device) == VK_SUCCESS, "gate-device");
    vkGetDeviceQueue(gate.device, 0, 0, &gate.queue);
    gate.export_fence = (PFN_vkGetFenceFdKHR)vkGetDeviceProcAddr(gate.device, "vkGetFenceFdKHR");
    require(gate.export_fence != NULL, "gate-export-entry");
    const VkSemaphoreTypeCreateInfo type = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    const VkSemaphoreCreateInfo semaphore = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
    require(vkCreateSemaphore(gate.device, &semaphore, NULL, &gate.timeline) == VK_SUCCESS, "gate-timeline");
    const VkExportFenceCreateInfo export = {.sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT};
    const VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .pNext = &export};
    require(vkCreateFence(gate.device, &fence, NULL, &gate.fence) == VK_SUCCESS, "gate-exportable-fence");
    return gate;
}

static int egl_completion_fence(EGLDisplay display)
{
    const PFNEGLCREATESYNCKHRPROC create = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    const PFNEGLDESTROYSYNCKHRPROC destroy = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    const PFNEGLDUPNATIVEFENCEFDANDROIDPROC duplicate =
        (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");
    require(create && destroy && duplicate, "egl-export-entry");
    EGLSyncKHR sync = create(display, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
    require(sync != EGL_NO_SYNC_KHR, "egl-producer-sync");
    glFlush();
    const int fd = duplicate(display, sync);
    require(destroy(display, sync) && fd >= 0, "egl-producer-fd");
    return fd;
}

static void gated_flip(EGLDisplay display, struct kms_flip flip, uint32_t framebuffer, struct producer_gate *gate)
{
    const int renderer_fd = egl_completion_fence(display);
    ++gate->value;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    const VkTimelineSemaphoreSubmitInfo timeline = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &gate->value};
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &timeline,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &gate->timeline, .pWaitDstStageMask = &stage};
    require(vkQueueSubmit(gate->queue, 1, &submit, gate->fence) == VK_SUCCESS, "gate-submit");
    const VkFenceGetFdInfoKHR get = {.sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR,
        .fence = gate->fence, .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT};
    int gate_fd = -1;
    require(gate->export_fence(gate->device, &get, &gate_fd) == VK_SUCCESS && gate_fd >= 0,
        "gate-export-fd");

    // Merge the renderer's real fence with a controlled wait. The gate only
    // delays the KMS commit and does not submit any Vulkan frame.
    struct sync_merge_data merge = {.name = "Virgl producer", .fd2 = renderer_fd, .fence = -1};
    require(!ioctl(gate_fd, SYNC_IOC_MERGE, &merge) && merge.fence >= 0, "merge-producer-fences");
    close(gate_fd);
    require(kms_sync_file_status(merge.fence) == 0, "producer-pending");
    const int out_fence = kms_commit_flip(flip, framebuffer, merge.fence);
    struct pollfd pending = {.fd = out_fence, .events = POLLIN};
    require(poll(&pending, 1, 25) == 0 && kms_sync_file_status(merge.fence) == 0, "flip-waits-for-producer");
    const VkSemaphoreSignalInfo release = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
        .semaphore = gate->timeline, .value = gate->value};
    require(vkSignalSemaphore(gate->device, &release) == VK_SUCCESS, "gate-release");
    kms_wait_flip(out_fence);
    require(kms_sync_file_status(merge.fence) == 1 && kms_sync_file_status(renderer_fd) == 1,
        "producer-completed");
    close(merge.fence);
    close(renderer_fd);
}

static void destroy_gate(struct producer_gate gate)
{
    require(vkQueueWaitIdle(gate.queue) == VK_SUCCESS, "gate-idle");
    vkDestroyFence(gate.device, gate.fence, NULL);
    vkDestroySemaphore(gate.device, gate.timeline, NULL);
    vkDestroyDevice(gate.device, NULL);
    vkDestroyInstance(gate.instance, NULL);
}
#endif

int main(int argc, char **argv)
{
    const bool crop = argc == 2 && !strcmp(argv[1], "--crop");
#ifdef UML_GBM_EXPLICIT_FENCE
    const bool explicit_fence = argc == 2 && !strcmp(argv[1], "--explicit");
#else
    const bool explicit_fence = false;
#endif
    require(argc == 1 || crop || explicit_fence, "arguments");
    const unsigned buffer_width = crop ? CanvasWidth : Width;
    const unsigned buffer_height = crop ? CanvasHeight : Height;
    const unsigned x = crop ? CropX : 0;
    const unsigned y = crop ? CropY : 0;
    const int fd = kms_open_card();
    require(fd >= 0, "open-kms");
    drmModeRes *resources = drmModeGetResources(fd);
    require(resources && resources->count_crtcs == 1, "find-crtc");
    const uint32_t crtc = resources->crtcs[0];
    drmModeFreeResources(resources);
    struct gbm_device *device = gbm_create_device(fd);
    require(device != NULL, "gbm-device");
    EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, device, NULL);
    require(display != EGL_NO_DISPLAY && eglInitialize(display, NULL, NULL), "egl-display");
    require(eglBindAPI(EGL_OPENGL_ES_API), "bind-api");
    const EGLConfig config = window_config(display);
    const EGLint context_attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
    require(context != EGL_NO_CONTEXT, "egl-context");
    struct gbm_surface *gbm = gbm_surface_create(device, buffer_width, buffer_height, GBM_FORMAT_XRGB8888,
        GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
    require(gbm != NULL, "gbm-surface");
    EGLSurface surface = eglCreatePlatformWindowSurface(display, config, gbm, NULL);
    require(surface != EGL_NO_SURFACE && eglMakeCurrent(display, surface, surface, context), "egl-window");
    printf("UML_VIRGL_GBM_RENDERER=%s\n", (const char *)glGetString(GL_RENDERER));

#ifdef UML_GBM_EXPLICIT_FENCE
    struct producer_gate gate = {0};
    struct kms_flip flip = {0};
    if (explicit_fence) {
        alarm(30);
        require(!drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1), "enable-atomic");
        gate = create_gate(display);
    }
#endif
    struct gbm_bo *previous = NULL;
    uint32_t previous_id = 0, previous_resource = 0;
    for (unsigned frame = 0; frame < Frames; ++frame) {
        render(frame, buffer_height, x, y);
        require(eglSwapBuffers(display, surface), "swap");
        struct gbm_bo *bo = gbm_surface_lock_front_buffer(gbm);
        require(bo != NULL && bo != previous, "lock-front-buffer");
        uint32_t resource;
        const uint32_t id = framebuffer(fd, bo, &resource);
        require(resource != previous_resource, "rotate-resource");
        if (!previous) {
            kms_modeset_framebuffer_at(fd, id, x, y, Width, Height);
#ifdef UML_GBM_EXPLICIT_FENCE
            if (explicit_fence)
                flip = kms_find_active_flip(fd, id);
#endif
        } else {
#ifdef UML_GBM_EXPLICIT_FENCE
            if (explicit_fence)
                gated_flip(display, flip, id, &gate);
            else
#endif
            wait_for_flip(fd, crtc, id);
            require(drmModeRmFB(fd, previous_id) == 0, "remove-framebuffer");
            gbm_surface_release_buffer(gbm, previous);
        }
        previous = bo;
        previous_id = id;
        previous_resource = resource;
    }
#ifdef UML_GBM_EXPLICIT_FENCE
    if (explicit_fence) {
        destroy_gate(gate);
        alarm(0);
        printf("UML_VIRGL_GBM_EXPLICIT=pass gated=%u\n", Frames - 1);
    }
#endif
    printf("UML_VIRGL_GBM_SCANOUT=pass frames=%d flips=%d resource=%u buffer=%ux%u src=%u,%u\n",
        Frames, Frames - 1, previous_resource, buffer_width, buffer_height, x, y);
    fflush(stdout);
    // Keep the final frame on display for the host screenshot.
    for (;;)
        pause();
}
