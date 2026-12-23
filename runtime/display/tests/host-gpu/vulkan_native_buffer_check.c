// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#define VK_USE_PLATFORM_OHOS
#include <hilog/log.h>
#include "vulkan_native_buffer_check.h"
#include "vulkan_native_buffer_protocol.h"
#ifdef UML_GPU_CHECK_HAP
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#endif
#include <vulkan/vulkan.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOG(...) OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UmlVulkanMemory", __VA_ARGS__)
#define VK_TRY(call) do { VkResult result = (call); if (result != VK_SUCCESS) { \
    LOG("%{public}s result=%{public}d", #call, result); goto done; \
} } while (0)

enum { Side = 64, TransferBytes = UML_NATIVE_BUFFER_SIZE };
enum {
    PrimeWidth = 500, PrimeHeight = 500, PrimeRowPixels = 512,
    PrimeBytes = PrimeRowPixels * PrimeHeight * sizeof(uint32_t),
    BlobAlignment = 16 * 1024,
};
static const uint32_t initial = UML_NATIVE_BUFFER_INPUT;
static const uint32_t written = UML_NATIVE_BUFFER_OUTPUT;

struct gpu {
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
};


static bool create_gpu(struct gpu *gpu, bool prime_sync)
{
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "UML NativeBuffer check", .apiVersion = VK_API_VERSION_1_1};
    const VkInstanceCreateInfo instance = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app};
    VK_TRY(vkCreateInstance(&instance, NULL, &gpu->instance));
    uint32_t count = 1;
    VkResult result = vkEnumeratePhysicalDevices(gpu->instance, &count, &gpu->physical);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE)
        goto done;
    if (!count)
        goto done;
    VkQueueFamilyProperties families[32];
    count = sizeof(families) / sizeof(families[0]);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu->physical, &count, families);
    for (gpu->family = 0; gpu->family < count; ++gpu->family) {
        if (families[gpu->family].queueCount && (families[gpu->family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            break;
    }
    if (gpu->family == count)
        goto done;
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = gpu->family, .queueCount = 1, .pQueuePriorities = &priority};
    const char *extensions[] = {VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME};
    const VkDeviceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
        .enabledExtensionCount = prime_sync ? 3 : 1, .ppEnabledExtensionNames = extensions};
    VK_TRY(vkCreateDevice(gpu->physical, &create, NULL, &gpu->device));
    vkGetDeviceQueue(gpu->device, gpu->family, 0, &gpu->queue);
    return true;

done:
    return false;
}

static bool all_words(const void *mapping, size_t bytes, uint32_t expected)
{
    const volatile uint32_t *words = mapping;
    for (size_t i = 0; i < bytes / sizeof(*words); ++i) {
        if (words[i] != expected) {
            LOG("pixel_mismatch at=%{public}zu got=%{public}08x expected=%{public}08x", i, words[i], expected);
            return false;
        }
    }
    return true;
}

static uint32_t select_memory(VkPhysicalDevice physical, uint32_t mask, VkMemoryPropertyFlags required)
{
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if ((mask & (1U << i)) && (properties.memoryTypes[i].propertyFlags & required) == required)
            return i;
    }
    return UINT32_MAX;
}

static bool test_buffer(struct gpu *gpu, OH_NativeBuffer *native, void *alias)
{
    const VkExternalMemoryHandleTypeFlagBits handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkPhysicalDeviceExternalBufferInfo query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, .usage = usage, .handleType = handle};
    VkExternalBufferProperties properties = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(gpu->physical, &query, &properties);
    LOG("external_buffer features=0x%{public}x compatible=0x%{public}x",
        properties.externalMemoryProperties.externalMemoryFeatures,
        properties.externalMemoryProperties.compatibleHandleTypes);
    if (!(properties.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT))
        return false;

    VkBuffer source = VK_NULL_HANDLE, witness = VK_NULL_HANDLE;
    VkDeviceMemory imported = VK_NULL_HANDLE, host = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    void *readback = NULL;
    bool pass = false;
    PFN_vkGetNativeBufferPropertiesOHOS get_properties =
        (PFN_vkGetNativeBufferPropertiesOHOS)vkGetDeviceProcAddr(gpu->device, "vkGetNativeBufferPropertiesOHOS");
    if (!get_properties) {
        LOG("vkGetNativeBufferPropertiesOHOS missing");
        goto done;
    }
    VkNativeBufferPropertiesOHOS native_props = {.sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
    VK_TRY(get_properties(gpu->device, native, &native_props));
    LOG("native_properties allocated=%{public}llu types=0x%{public}x",
        (unsigned long long)native_props.allocationSize, native_props.memoryTypeBits);
    const VkExternalMemoryBufferCreateInfo external = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = handle};
    VkBufferCreateInfo create = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = &external, .size = TransferBytes, .usage = usage};
    VK_TRY(vkCreateBuffer(gpu->device, &create, NULL, &source));
    VkMemoryRequirements requirement;
    vkGetBufferMemoryRequirements(gpu->device, source, &requirement);
    const uint32_t type = select_memory(gpu->physical, requirement.memoryTypeBits & native_props.memoryTypeBits, 0);
    if (type == UINT32_MAX || requirement.size > native_props.allocationSize) {
        LOG("import requirements size=%{public}llu mask=0x%{public}x",
            (unsigned long long)requirement.size, requirement.memoryTypeBits);
        goto done;
    }
    const VkImportNativeBufferInfoOHOS import = {
        .sType = VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, .buffer = native};
    const VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .pNext = &import, .buffer = source};
    VkMemoryAllocateInfo memory = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dedicated,
        .allocationSize = native_props.allocationSize, .memoryTypeIndex = type};
    VK_TRY(vkAllocateMemory(gpu->device, &memory, NULL, &imported));
    VK_TRY(vkBindBufferMemory(gpu->device, source, imported, 0));
    LOG("native_vk_buffer_bind=pass");

    create.pNext = NULL;
    create.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK_TRY(vkCreateBuffer(gpu->device, &create, NULL, &witness));
    vkGetBufferMemoryRequirements(gpu->device, witness, &requirement);
    const uint32_t witness_type = select_memory(gpu->physical, requirement.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (witness_type == UINT32_MAX) {
        LOG("witness coherent memory missing");
        goto done;
    }
    memory.pNext = NULL;
    memory.allocationSize = requirement.size;
    memory.memoryTypeIndex = witness_type;
    VK_TRY(vkAllocateMemory(gpu->device, &memory, NULL, &host));
    VK_TRY(vkBindBufferMemory(gpu->device, witness, host, 0));
    VK_TRY(vkMapMemory(gpu->device, host, 0, TransferBytes, 0, &readback));

    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = gpu->family};
    VK_TRY(vkCreateCommandPool(gpu->device, &pool_info, NULL, &pool));
    VkCommandBuffer command;
    const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VK_TRY(vkAllocateCommandBuffers(gpu->device, &commands, &command));
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_TRY(vkBeginCommandBuffer(command, &begin));
    VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &barrier, 0, NULL, 0, NULL);
    const VkBufferCopy copy = {.size = TransferBytes};
    vkCmdCopyBuffer(command, source, witness, 1, &copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &barrier, 0, NULL, 0, NULL);
    vkCmdFillBuffer(command, source, 0, TransferBytes, written);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &barrier, 0, NULL, 0, NULL);
    VK_TRY(vkEndCommandBuffer(command));
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_TRY(vkCreateFence(gpu->device, &fence_info, NULL, &fence));
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &command};
    VK_TRY(vkQueueSubmit(gpu->queue, 1, &submit, fence));
    VK_TRY(vkWaitForFences(gpu->device, 1, &fence, VK_TRUE, 2000000000ULL));
    const bool input = all_words(readback, TransferBytes, initial);
    const bool output = all_words(alias, TransferBytes, written);
    LOG("native_vk_buffer_gpu_read=%{public}d gpu_write=%{public}d", input, output);
    pass = input && output;

done:
    vkDeviceWaitIdle(gpu->device);
    if (readback)
        vkUnmapMemory(gpu->device, host);
    if (fence)
        vkDestroyFence(gpu->device, fence, NULL);
    if (pool)
        vkDestroyCommandPool(gpu->device, pool, NULL);
    if (source)
        vkDestroyBuffer(gpu->device, source, NULL);
    if (witness)
        vkDestroyBuffer(gpu->device, witness, NULL);
    if (imported)
        vkFreeMemory(gpu->device, imported, NULL);
    if (host)
        vkFreeMemory(gpu->device, host, NULL);
    return pass;
}

#ifdef UML_GPU_CHECK_HAP
struct uml_native_buffer_probe {
    OH_NativeBuffer *native;
    OHNativeWindowBuffer *window;
    void *alias;
    int fd;
};

static bool uml_native_buffer_probe_create(struct uml_native_buffer_probe *buffer)
{
    *buffer = (struct uml_native_buffer_probe){.alias = MAP_FAILED, .fd = -1};
    const OH_NativeBuffer_Config config = {.width = Side, .height = Side,
        .format = NATIVEBUFFER_PIXEL_FMT_RGBA_8888,
        .usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE |
            NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_MEM_DMA};
    buffer->native = OH_NativeBuffer_Alloc(&config);
    buffer->window = buffer->native ?
        OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(buffer->native) : NULL;
    BufferHandle *handle = buffer->window ? OH_NativeWindow_GetBufferHandleFromNative(buffer->window) : NULL;
    if (!handle || handle->fd < 0 || handle->size < TransferBytes) {
        LOG("native_handle unavailable");
        return false;
    }
    buffer->fd = handle->fd;
    struct stat stat = {0};
    errno = 0;
    const int stat_result = fstat(buffer->fd, &stat);
    const int stat_error = errno;
    LOG("native_handle fd=%{public}d size=%{public}d stride=%{public}d page=%{public}ld "
        "fstat=%{public}d errno=%{public}d mode=0%{public}o st_size=%{public}lld",
        buffer->fd, handle->size, handle->stride, sysconf(_SC_PAGESIZE),
        stat_result, stat_error, (unsigned)stat.st_mode, (long long)stat.st_size);
    buffer->alias = mmap(NULL, TransferBytes, PROT_READ | PROT_WRITE, MAP_SHARED, buffer->fd, 0);
    if (buffer->alias == MAP_FAILED) {
        LOG("native_fd_mmap errno=%{public}d", errno);
        return false;
    }
    LOG("native_fd_mmap=pass regular_backing=%{public}d", stat_result == 0 && S_ISREG(stat.st_mode));
    return true;
}

static void uml_native_buffer_probe_destroy(struct uml_native_buffer_probe *buffer)
{
    if (buffer->alias != MAP_FAILED)
        munmap(buffer->alias, TransferBytes);
    if (buffer->window)
        OH_NativeWindow_DestroyNativeWindowBuffer(buffer->window);
    if (buffer->native)
        OH_NativeBuffer_Unreference(buffer->native);
}
#endif

bool uml_native_buffer_probe_exchange(OH_NativeBuffer *native, void *alias)
{
    struct gpu gpu = {0};
    const bool pass = create_gpu(&gpu, false) && test_buffer(&gpu, native, alias);
    if (gpu.device)
        vkDestroyDevice(gpu.device, NULL);
    if (gpu.instance)
        vkDestroyInstance(gpu.instance, NULL);
    return pass;
}

#ifdef UML_GPU_CHECK_HAP
static void prime_buffer_ownership(const struct gpu *gpu, VkCommandBuffer command, VkBuffer buffer, bool acquire)
{
    const VkBufferMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = acquire ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = acquire ? VK_ACCESS_TRANSFER_WRITE_BIT : 0,
        .srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : gpu->family,
        .dstQueueFamilyIndex = acquire ? gpu->family : VK_QUEUE_FAMILY_FOREIGN_EXT,
        .buffer = buffer, .size = VK_WHOLE_SIZE};
    vkCmdPipelineBarrier(command, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
        acquire ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, NULL, 1, &barrier, 0, NULL);
}

#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
static bool egl_wait_prime_frame(EGLDisplay display, int fd)
{
    if (fd < 0)
        return true;
    const PFNEGLCREATESYNCKHRPROC create = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    const PFNEGLWAITSYNCKHRPROC wait = (PFNEGLWAITSYNCKHRPROC)eglGetProcAddress("eglWaitSyncKHR");
    const PFNEGLDESTROYSYNCKHRPROC destroy = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    const EGLint attributes[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fd, EGL_NONE};
    EGLSyncKHR sync = create && wait && destroy ?
        create(display, EGL_SYNC_NATIVE_FENCE_ANDROID, attributes) : EGL_NO_SYNC_KHR;
    if (sync == EGL_NO_SYNC_KHR) {
        close(fd);
        return false;
    }
    const bool ok = wait(display, sync, 0) == EGL_TRUE;
    destroy(display, sync);
    return ok;
}

static int egl_export_prime_reader(EGLDisplay display)
{
    const PFNEGLCREATESYNCKHRPROC create = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    const PFNEGLDUPNATIVEFENCEFDANDROIDPROC duplicate =
        (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");
    const PFNEGLDESTROYSYNCKHRPROC destroy = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    if (!create || !duplicate || !destroy)
        return -1;
    EGLSyncKHR sync = create(display, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
    if (sync == EGL_NO_SYNC_KHR)
        return -1;
    glFlush();
    const int fd = duplicate(display, sync);
    destroy(display, sync);
    return fd;
}
#endif

static void check_prime_pixel_buffer(const struct gpu *gpu, VkBuffer buffer,
    OH_NativeBuffer *native, const char *source, bool use_copy)
{
    unsigned frames = 0, sync_fds = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore semaphore = VK_NULL_HANDLE;
#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
    struct uml_prime_texture_probe *copy = NULL;
    int reader = -1;
    unsigned reader_fds = 0, producer_fds = 0;
#endif
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    OHNativeWindowBuffer *client = NULL;
    EGLImageKHR egl_image = EGL_NO_IMAGE_KHR;
    GLuint pbo = 0, texture = 0, framebuffer = 0;
    bool current = false, submitted = false;
    const EGLint config_args[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE
    };
    const EGLint surface_args[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    const EGLint context_args[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig config;
    EGLint count = 0;
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, NULL, NULL) ||
        !eglBindAPI(EGL_OPENGL_ES_API) || !eglChooseConfig(display, config_args, &config, 1, &count) || !count)
        goto done;
    surface = eglCreatePbufferSurface(display, config, surface_args);
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_args);
    if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT || !eglMakeCurrent(display, surface, surface, context))
        goto done;
    current = true;
    const size_t row_bytes = PrimeRowPixels * sizeof(uint32_t);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    const PFN_vkGetSemaphoreFdKHR export_fence =
        (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(gpu->device, "vkGetSemaphoreFdKHR");
    if (use_copy) {
#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
        const PFNEGLCREATEIMAGEKHRPROC create_image =
            (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
        const PFNGLEGLIMAGETARGETTEXTURE2DOESPROC bind_image =
            (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
        OH_NativeBuffer *image = NULL;
        if (!export_fence || !create_image || !bind_image)
            goto done;
        copy = uml_prime_texture_probe_create(native, PrimeBytes, PrimeWidth, PrimeHeight, row_bytes, &image);
        if (!copy)
            goto done;
        client = OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(image);
        if (!client)
            goto done;
        const EGLint attributes[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        egl_image = create_image(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_OHOS, client, attributes);
        if (egl_image == EGL_NO_IMAGE_KHR) {
            LOG("prime_copy_egl_image error=0x%{public}x", eglGetError());
            goto done;
        }
        bind_image(GL_TEXTURE_2D, egl_image);
        const VkExportSemaphoreCreateInfo external = {.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
            .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
        const VkSemaphoreCreateInfo ready = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &external};
        VK_TRY(vkCreateSemaphore(gpu->device, &ready, NULL, &semaphore));
#else
        goto done;
#endif
    } else {
        const PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC get_client =
            (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)eglGetProcAddress("eglGetNativeClientBufferANDROID");
        const PFNGLBUFFERSTORAGEEXTERNALEXTPROC import_buffer =
            (PFNGLBUFFERSTORAGEEXTERNALEXTPROC)eglGetProcAddress("glBufferStorageExternalEXT");
        if (!get_client || !import_buffer)
            goto done;
        client = get_client((const struct AHardwareBuffer *)native);
        if (!client)
            goto done;
        glGenBuffers(1, &pbo);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
        import_buffer(GL_PIXEL_UNPACK_BUFFER, 0, row_bytes * PrimeHeight, client, 0);
        const GLenum import_error = glGetError();
        LOG("prime_external_pbo source=%{public}s error=0x%{public}x", source, import_error);
        if (import_error != GL_NO_ERROR)
            goto done;
        glPixelStorei(GL_UNPACK_ROW_LENGTH, PrimeRowPixels);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, PrimeWidth, PrimeHeight);
    }
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    const GLenum framebuffer_status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (framebuffer_status != GL_FRAMEBUFFER_COMPLETE) {
        LOG("prime_framebuffer status=0x%{public}x mode=%{public}s", framebuffer_status, use_copy ? "copy" : "pbo");
        goto done;
    }

    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = gpu->family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_TRY(vkCreateCommandPool(gpu->device, &pool_info, NULL, &pool));
    VK_TRY(vkCreateFence(gpu->device, &fence_info, NULL, &fence));
    VkCommandBuffer command;
    const VkCommandBufferAllocateInfo command_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VK_TRY(vkAllocateCommandBuffers(gpu->device, &command_info, &command));
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &command,
        .signalSemaphoreCount = use_copy ? 1 : 0, .pSignalSemaphores = use_copy ? &semaphore : NULL};

    for (; frames < 16; ++frames) {
        const uint32_t first = 0xff225d40 | frames;
        const uint32_t last = 0xffac1390 | frames;
        VK_TRY(vkBeginCommandBuffer(command, &begin));
        if (use_copy && frames)
            prime_buffer_ownership(gpu, command, buffer, true);
        vkCmdFillBuffer(command, buffer, 0, PrimeWidth * sizeof(uint32_t), first);
        vkCmdFillBuffer(command, buffer, row_bytes * (PrimeHeight - 1), PrimeWidth * sizeof(uint32_t), last);
        if (use_copy)
            prime_buffer_ownership(gpu, command, buffer, false);
        VK_TRY(vkEndCommandBuffer(command));
        VK_TRY(vkQueueSubmit(gpu->queue, 1, &submit, fence));
        submitted = true;
        if (use_copy) {
            int fd = -1;
            const VkSemaphoreGetFdInfoKHR get = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                .semaphore = semaphore, .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
            VK_TRY(export_fence(gpu->device, &get, &fd));
#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
            int ready = -1;
            producer_fds += fd >= 0;
            reader_fds += reader >= 0;
            const bool copied = uml_prime_texture_probe_copy(copy, fd, reader, &ready);
            reader = -1;
            if (!copied)
                goto done;
            sync_fds += ready >= 0;
            if (!egl_wait_prime_frame(display, ready)) {
                LOG("prime_copy_egl_wait error=0x%{public}x", eglGetError());
                goto done;
            }
#else
            if (fd >= 0)
                close(fd);
            goto done;
#endif
        } else {
            VK_TRY(vkWaitForFences(gpu->device, 1, &fence, VK_TRUE, UINT64_C(1000000000)));
            submitted = false;
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, PrimeWidth, PrimeHeight, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        }
        uint32_t first_pixel = 0, last_pixel = 0;
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &first_pixel);
        glReadPixels(PrimeWidth - 1, PrimeHeight - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &last_pixel);
        const GLenum error = glGetError();
        const uint32_t expected_first = use_copy ? (first & 0xff00ff00) | ((first & 0x00ff0000) >> 16) |
            ((first & 0x000000ff) << 16) : first;
        const uint32_t expected_last = use_copy ? (last & 0xff00ff00) | ((last & 0x00ff0000) >> 16) |
            ((last & 0x000000ff) << 16) : last;
        if (error != GL_NO_ERROR || first_pixel != expected_first || last_pixel != expected_last) {
            LOG("prime_pixels mode=%{public}s frame=%{public}u first=%{public}08x last=%{public}08x error=0x%{public}x",
                use_copy ? "copy" : "pbo", frames, first_pixel, last_pixel, error);
            break;
        }
#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
        if (use_copy && frames + 1 < 16)
            reader = egl_export_prime_reader(display);
#endif
        if (submitted) {
            VK_TRY(vkWaitForFences(gpu->device, 1, &fence, VK_TRUE, UINT64_C(1000000000)));
            submitted = false;
        }
        VK_TRY(vkResetFences(gpu->device, 1, &fence));
        VK_TRY(vkResetCommandBuffer(command, 0));
    }

done:
    if (submitted)
        (void)vkQueueWaitIdle(gpu->queue);
    if (fence)
        vkDestroyFence(gpu->device, fence, NULL);
    if (pool)
        vkDestroyCommandPool(gpu->device, pool, NULL);
    if (semaphore)
        vkDestroySemaphore(gpu->device, semaphore, NULL);
    if (current) {
        glFinish();
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(1, &texture);
        glDeleteBuffers(1, &pbo);
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (egl_image != EGL_NO_IMAGE_KHR) {
        const PFNEGLDESTROYIMAGEKHRPROC destroy = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
        if (destroy)
            destroy(display, egl_image);
    }
    if (client)
        OH_NativeWindow_DestroyNativeWindowBuffer(client);
    if (context != EGL_NO_CONTEXT)
        eglDestroyContext(display, context);
    if (surface != EGL_NO_SURFACE)
        eglDestroySurface(display, surface);
    if (display != EGL_NO_DISPLAY)
        eglTerminate(display);
#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
    if (reader >= 0)
        close(reader);
    if (use_copy)
        LOG("prime_texture_waits source=%{public}s producer=%{public}u reader=%{public}u",
            source, producer_fds, reader_fds);
    uml_prime_texture_probe_destroy(copy);
#endif
    LOG("UML_NATIVE_PRIME_FRAMES=%{public}u source=%{public}s mode=%{public}s sync_fds=%{public}u",
        frames, source, use_copy ? "copy" : "pbo", sync_fds);
}

static void check_allocated_prime_buffer(const struct gpu *gpu)
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const OH_NativeBuffer_Config config = {
        .width = (PrimeBytes + BlobAlignment - 1) & ~(BlobAlignment - 1), .height = 1,
        .format = NATIVEBUFFER_PIXEL_FMT_BLOB,
        .usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_HW_RENDER |
            NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_MEM_DMA,
    };
    OH_NativeBuffer *native = OH_NativeBuffer_Alloc(&config);
    if (!native) {
        LOG("prime_blob_allocation failed");
        return;
    }

    const PFN_vkGetNativeBufferPropertiesOHOS get_properties =
        (PFN_vkGetNativeBufferPropertiesOHOS)vkGetDeviceProcAddr(gpu->device, "vkGetNativeBufferPropertiesOHOS");
    if (!get_properties)
        goto done;
    VkNativeBufferPropertiesOHOS properties = {.sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
    VK_TRY(get_properties(gpu->device, native, &properties));
    const VkExternalMemoryBufferCreateInfo external = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS};
    const VkBufferCreateInfo create = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = &external, .size = PrimeBytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VK_TRY(vkCreateBuffer(gpu->device, &create, NULL, &buffer));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(gpu->device, buffer, &requirements);
    const uint32_t memory_type = select_memory(gpu->physical,
        requirements.memoryTypeBits & properties.memoryTypeBits, 0);
    LOG("prime_allocated_blob size=%{public}llu types=0x%{public}x selected=%{public}u",
        (unsigned long long)properties.allocationSize, properties.memoryTypeBits, memory_type);
    if (memory_type == UINT32_MAX || requirements.size > properties.allocationSize)
        goto done;

    const VkImportNativeBufferInfoOHOS import = {
        .sType = VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, .buffer = native};
    const VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .pNext = &import, .buffer = buffer};
    const VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &dedicated, .allocationSize = properties.allocationSize, .memoryTypeIndex = memory_type};
    VK_TRY(vkAllocateMemory(gpu->device, &allocate, NULL, &memory));
    VK_TRY(vkBindBufferMemory(gpu->device, buffer, memory, 0));
    check_prime_pixel_buffer(gpu, buffer, native, "allocated", false);
#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
    check_prime_pixel_buffer(gpu, buffer, native, "allocated", true);
#endif

done:
    if (buffer)
        vkDestroyBuffer(gpu->device, buffer, NULL);
    if (memory)
        vkFreeMemory(gpu->device, memory, NULL);
    OH_NativeBuffer_Unreference(native);
}

static bool check_native_export(struct gpu *gpu, VkDeviceSize bytes, bool dedicated)
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    OH_NativeBuffer *native = NULL;
    OHNativeWindowBuffer *window = NULL;
    void *mapped = NULL, *alias = MAP_FAILED;
    bool pass = false;
    const VkExternalMemoryHandleTypeFlagBits type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkExternalMemoryBufferCreateInfo external = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = type};
    const VkBufferCreateInfo create = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = &external, .size = bytes, .usage = usage};
    VK_TRY(vkCreateBuffer(gpu->device, &create, NULL, &buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(gpu->device, buffer, &req);
    const uint32_t memory_type = select_memory(gpu->physical, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memory_type == UINT32_MAX)
        goto done;

    const VkMemoryDedicatedAllocateInfo dedicated_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = buffer};
    const VkExportMemoryAllocateInfo export = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .pNext = dedicated ? &dedicated_info : NULL, .handleTypes = type};
    const VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &export, .allocationSize = dedicated ? req.size :
            (req.size + BlobAlignment - 1) & ~((VkDeviceSize)BlobAlignment - 1),
        .memoryTypeIndex = memory_type};
    LOG("native_export_allocate dedicated=%{public}d size=%{public}llu type=%{public}u",
        dedicated, (unsigned long long)req.size, memory_type);
    VK_TRY(vkAllocateMemory(gpu->device, &allocate, NULL, &memory));
    VK_TRY(vkBindBufferMemory(gpu->device, buffer, memory, 0));
    PFN_vkGetMemoryNativeBufferOHOS get_native =
        (PFN_vkGetMemoryNativeBufferOHOS)vkGetDeviceProcAddr(gpu->device, "vkGetMemoryNativeBufferOHOS");
    if (!get_native)
        goto done;
    const VkMemoryGetNativeBufferInfoOHOS get = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_GET_NATIVE_BUFFER_INFO_OHOS, .memory = memory};
    VK_TRY(get_native(gpu->device, &get, &native));
    window = OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(native);
    BufferHandle *handle = window ? OH_NativeWindow_GetBufferHandleFromNative(window) : NULL;
    if (!handle)
        goto done;
    LOG("native_export_layout bytes=%{public}llu width=%{public}d height=%{public}d stride=%{public}d format=%{public}d size=%{public}d",
        (unsigned long long)bytes, handle->width, handle->height, handle->stride, handle->format, handle->size);
    if (handle->size <= 0 || (VkDeviceSize)handle->size < bytes)
        goto done;
    alias = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, handle->fd, 0);
    if (alias == MAP_FAILED)
        goto done;
    VK_TRY(vkMapMemory(gpu->device, memory, 0, bytes, 0, &mapped));
    for (size_t i = 0; i < bytes / sizeof(uint32_t); ++i)
        ((uint32_t *)mapped)[i] = initial;
    pass = all_words(alias, bytes, initial);
    if (pass && bytes == PrimeBytes) {
        vkUnmapMemory(gpu->device, memory);
        mapped = NULL;
        const bool imported = uml_native_buffer_probe_exchange(native, alias);
        LOG("prime_export_other_vk_device=%{public}s", imported ? "pass" : "fail");
        check_prime_pixel_buffer(gpu, buffer, native, "exported", false);
#ifdef UML_OHOS_PRIME_TEXTURE_CHECK
        check_prime_pixel_buffer(gpu, buffer, native, "exported", true);
#endif
    }

done:
    if (mapped)
        vkUnmapMemory(gpu->device, memory);
    if (alias != MAP_FAILED)
        munmap(alias, bytes);
    if (window)
        OH_NativeWindow_DestroyNativeWindowBuffer(window);
    if (native)
        OH_NativeBuffer_Unreference(native);
    if (buffer)
        vkDestroyBuffer(gpu->device, buffer, NULL);
    if (memory)
        vkFreeMemory(gpu->device, memory, NULL);
    LOG("UML_NATIVE_BUFFER_EXPORT bytes=%{public}llu dedicated=%{public}d pass=%{public}d",
        (unsigned long long)bytes, dedicated, pass);
    return pass;
}

int uml_vulkan_native_buffer_check(void)
{
    struct gpu gpu = {0};
    if (create_gpu(&gpu, false)) {
        check_native_export(&gpu, TransferBytes, false);
        check_native_export(&gpu, TransferBytes, true);
    }
    if (gpu.device)
        vkDestroyDevice(gpu.device, NULL);
    if (gpu.instance)
        vkDestroyInstance(gpu.instance, NULL);
    struct gpu prime = {0};
    if (create_gpu(&prime, true)) {
        check_native_export(&prime, PrimeBytes, false);
        check_allocated_prime_buffer(&prime);
    }
    if (prime.device)
        vkDestroyDevice(prime.device, NULL);
    if (prime.instance)
        vkDestroyInstance(prime.instance, NULL);
    struct uml_native_buffer_probe buffer;
    bool pass = false;
    if (!uml_native_buffer_probe_create(&buffer))
        goto done;

    void *native_map = NULL;
    const int mapped = OH_NativeBuffer_Map(buffer.native, &native_map);
    if (mapped || !native_map) {
        LOG("OH_NativeBuffer_Map result=%{public}d", mapped);
        goto done;
    }
    for (size_t i = 0; i < TransferBytes / sizeof(uint32_t); ++i)
        ((uint32_t *)buffer.alias)[i] = initial;
    const bool cpu_alias = all_words(native_map, TransferBytes, initial);
    const int unmapped = OH_NativeBuffer_Unmap(buffer.native);
    LOG("native_cpu_alias=%{public}d unmap=%{public}d", cpu_alias, unmapped);
    pass = cpu_alias && !unmapped && uml_native_buffer_probe_exchange(buffer.native, buffer.alias);

done:
    uml_native_buffer_probe_destroy(&buffer);
    LOG("UML_NATIVE_BUFFER_HOST_RESULT=%{public}s", pass ? "pass" : "fail");
    return pass ? EXIT_SUCCESS : EXIT_FAILURE;
}
#endif
