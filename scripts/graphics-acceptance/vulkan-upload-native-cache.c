// SPDX-License-Identifier: GPL-2.0-or-later
#define _POSIX_C_SOURCE 200809L
#define VK_USE_PLATFORM_OHOS
#include <errno.h>
#include <linux/dma-buf.h>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#define VULKAN_UPLOAD_EMBEDDED
#include "vulkan-upload.c"

enum backing { Coherent, Cached, Imported, Exported };

struct staging {
    VkBuffer buffer;
    VkDeviceMemory memory;
    OH_NativeBuffer *native;
    OHNativeWindowBuffer *window;
    void *data;
    int fd;
    size_t length;
};

static struct staging prepare_staging(VkPhysicalDevice physical, VkDevice device,
    const VkPhysicalDeviceMemoryProperties *properties, enum backing backing, bool fd_access)
{
    struct staging staging = {.fd = -1};
    const bool external_memory = backing == Imported || backing == Exported;
    const VkExternalMemoryHandleTypeFlagBits handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkExternalMemoryBufferCreateInfo external = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = handle};
    const VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = external_memory ? &external : NULL, .size = Bytes, .usage = usage};
    bool dedicated_export = false;
    if (external_memory) {
        const VkPhysicalDeviceExternalBufferInfo query = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, .usage = usage, .handleType = handle};
        VkExternalBufferProperties support = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
        vkGetPhysicalDeviceExternalBufferProperties(physical, &query, &support);
        const VkExternalMemoryFeatureFlags flags = support.externalMemoryProperties.externalMemoryFeatures;
        printf("external\tfeatures=0x%x\n", flags);
        require(flags & (backing == Imported ? VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT :
            VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT), "external buffer usage unsupported");
        dedicated_export = flags & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT;
    }
    check(vkCreateBuffer(device, &info, NULL, &staging.buffer), "create staging buffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, staging.buffer, &req);
    const VkExportMemoryAllocateInfo export = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .handleTypes = handle};
    VkImportNativeBufferInfoOHOS import = {.sType = VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS};
    VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .buffer = staging.buffer};
    const void *next = NULL;
    if (backing == Imported) {
        const OH_NativeBuffer_Config config = {.width = (Bytes + 16383) & ~16383, .height = 1,
            .format = NATIVEBUFFER_PIXEL_FMT_BLOB,
            .usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA |
                NATIVEBUFFER_USAGE_MEM_MMZ_CACHE | NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_HW_TEXTURE};
        staging.native = OH_NativeBuffer_Alloc(&config);
        require(staging.native != NULL, "allocate cached NativeBuffer");
        PFN_vkGetNativeBufferPropertiesOHOS get = (PFN_vkGetNativeBufferPropertiesOHOS)
            vkGetDeviceProcAddr(device, "vkGetNativeBufferPropertiesOHOS");
        require(get != NULL, "find NativeBuffer properties entry");
        VkNativeBufferPropertiesOHOS native_props = {.sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
        check(get(device, staging.native, &native_props), "query cached NativeBuffer");
        printf("import\tmask=0x%x\tbuffer-mask=0x%x\tbytes=%" PRIu64 "\n",
            native_props.memoryTypeBits, req.memoryTypeBits, native_props.allocationSize);
        require(native_props.allocationSize >= req.size, "import is smaller than buffer requirement");
        req.size = native_props.allocationSize;
        req.memoryTypeBits &= native_props.memoryTypeBits;
        import.buffer = staging.native;
        dedicated.pNext = &import;
        next = &dedicated;
    } else if (backing == Exported) {
        if (dedicated_export) {
            dedicated.pNext = &export;
            next = &dedicated;
        } else {
            next = &export;
        }
        req.size = (req.size + 16383) & ~(VkDeviceSize)16383;
    }
    const VkMemoryPropertyFlags required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        (backing == Coherent ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    uint32_t type = 0;
    for (; type < properties->memoryTypeCount; ++type) {
        const VkMemoryPropertyFlags flags = properties->memoryTypes[type].propertyFlags;
        if ((req.memoryTypeBits & (1u << type)) && (flags & required) == required &&
            (backing == Coherent || !(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)))
            break;
    }
    require(type < properties->memoryTypeCount, "no matching host memory type");
    printf("staging\tindex=%u\tflags=0x%x\tmask=0x%x\tbytes=%" PRIu64 "\n",
        type, properties->memoryTypes[type].propertyFlags, req.memoryTypeBits, req.size);
    const VkMemoryAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = next, .allocationSize = req.size, .memoryTypeIndex = type};
    check(vkAllocateMemory(device, &alloc, NULL, &staging.memory), "allocate staging memory");
    check(vkBindBufferMemory(device, staging.buffer, staging.memory, 0), "bind staging memory");
    if (backing == Exported) {
        PFN_vkGetMemoryNativeBufferOHOS get = (PFN_vkGetMemoryNativeBufferOHOS)
            vkGetDeviceProcAddr(device, "vkGetMemoryNativeBufferOHOS");
        require(get != NULL, "find NativeBuffer export entry");
        const VkMemoryGetNativeBufferInfoOHOS export_info = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_GET_NATIVE_BUFFER_INFO_OHOS, .memory = staging.memory};
        check(get(device, &export_info, &staging.native), "export cached Vulkan memory");
    }
    if (fd_access) {
        staging.window = OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(staging.native);
        BufferHandle *handle = staging.window ? OH_NativeWindow_GetBufferHandleFromNative(staging.window) : NULL;
        require(handle && handle->fd >= 0 && handle->size >= Bytes, "get host-visible NativeBuffer FD");
        staging.fd = handle->fd;
        staging.length = Bytes;
        staging.data = mmap(NULL, staging.length, PROT_READ | PROT_WRITE, MAP_SHARED, staging.fd, 0);
        require(staging.data != MAP_FAILED, "mmap NativeBuffer FD");
    } else {
        check(vkMapMemory(device, staging.memory, 0, VK_WHOLE_SIZE, 0, &staging.data), "map staging memory");
    }
    return staging;
}

static void dma_sync(int fd, uint64_t flags)
{
    struct dma_buf_sync sync = {.flags = flags | DMA_BUF_SYNC_WRITE};
    int result;
    do {
        result = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    } while (result < 0 && (errno == EINTR || errno == EAGAIN));
    if (result < 0) {
        fprintf(stderr, "dma_buf_sync\tphase=%s\terrno=%d\n",
            flags == DMA_BUF_SYNC_START ? "start" : "end", errno);
        exit(EXIT_FAILURE);
    }
}

static void record_ownership(VkCommandBuffer command, VkBuffer buffer, uint32_t family, bool acquire)
{
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(command, &begin), "begin external ownership command");
    const VkBufferMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = acquire ? 0 : VK_ACCESS_TRANSFER_READ_BIT,
        .dstAccessMask = acquire ? VK_ACCESS_TRANSFER_READ_BIT : 0,
        .srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : family,
        .dstQueueFamilyIndex = acquire ? family : VK_QUEUE_FAMILY_FOREIGN_EXT,
        .buffer = buffer, .size = VK_WHOLE_SIZE};
    vkCmdPipelineBarrier(command, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
        acquire ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, NULL, 1, &barrier, 0, NULL);
    check(vkEndCommandBuffer(command), "end external ownership command");
}

// Use the same read/write ordering cost on each mapping, without changing the
// Gadget runtime. Each CPU write is ordered before the next copy iteration.
static void ordered_copy(void *dst, const void *src)
{
    const unsigned char *end = (const unsigned char *)src + Bytes;
    __asm__ volatile(
        "1:\n\t"
        "ldr q0, [%[src]], #16\n\t"
        "dmb ish\n\t"
        "str q0, [%[dst]], #16\n\t"
        "dmb ish\n\t"
        "cmp %[src], %[end]\n\t"
        "b.ne 1b"
        : [src] "+&r"(src), [dst] "+&r"(dst)
        : [end] "r"(end)
        : "cc", "memory", "v0");
}

int run_control(const char *mode)
{
    const bool fd_access = strstr(mode, "-fd") != NULL;
    enum backing source = Coherent;
    if (!strcmp(mode, "cached"))
        source = Cached;
    else if (!strncmp(mode, "import-", 7))
        source = Imported;
    else if (!strncmp(mode, "export-", 7))
        source = Exported;
    printf("cache-mode\t%s\n", mode);

    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "UML cached upload probe", .apiVersion = VK_API_VERSION_1_1};
    const VkInstanceCreateInfo create = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance;
    check(vkCreateInstance(&create, NULL, &instance), "create instance");
    VkPhysicalDevice physical = select_device(instance, "Maleoon");
    const uint32_t family = graphics_family(physical);
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    const char *extensions[] = {VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME};
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = source >= Imported ? 2 : 0, .ppEnabledExtensionNames = extensions};
    VkDevice device;
    check(vkCreateDevice(physical, &device_info, NULL, &device), "create device");
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);

    struct staging staging = prepare_staging(physical, device, &properties, source, fd_access);
    struct mapped_buffer readback = make_buffer(device, &properties, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, "readback");
    const VkImageCreateInfo image_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {Width, Height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImage image;
    check(vkCreateImage(device, &image_info, NULL, &image), "create texture");
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, image, &req);
    VkDeviceMemory image_memory = allocate(device, &properties, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "texture");
    check(vkBindImageMemory(device, image, image_memory, 0), "bind texture");

    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family};
    VkCommandPool pool;
    check(vkCreateCommandPool(device, &pool_info, NULL, &pool), "create command pool");
    const VkCommandBufferAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = fd_access ? 4 : 2};
    VkCommandBuffer commands[4];
    check(vkAllocateCommandBuffers(device, &alloc, commands), "allocate commands");
    const unsigned first = fd_access ? 1 : 0;
    record_commands(commands[first], commands[first + 1], image, staging.buffer, readback.buffer);
    if (fd_access) {
        record_ownership(commands[0], staging.buffer, family, true);
        record_ownership(commands[3], staging.buffer, family, false);
    }
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    check(vkCreateFence(device, &fence_info, NULL, &fence), "create fence");
    const VkMappedMemoryRange range = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
        .memory = staging.memory, .size = VK_WHOLE_SIZE};
    unsigned char *input = malloc(Bytes);
    require(input != NULL, "allocate source");
    for (size_t i = 0; i < Bytes; ++i)
        input[i] = (unsigned char)(i ^ (i >> 8) ^ (i >> 16));

    for (int sample = -Warmup; sample < Samples; ++sample) {
        for (size_t i = 0; i < Bytes; ++i)
            input[i] ^= 0xff;
        const uint64_t start = now_ns(CLOCK_MONOTONIC);
        if (fd_access)
            dma_sync(staging.fd, DMA_BUF_SYNC_START);
        const uint64_t write_start = now_ns(CLOCK_MONOTONIC);
        ordered_copy(staging.data, input);
        const uint64_t write_end = now_ns(CLOCK_MONOTONIC);
        if (fd_access)
            dma_sync(staging.fd, DMA_BUF_SYNC_END);
        else if (source != Coherent)
            check(vkFlushMappedMemoryRanges(device, 1, &range), "flush staging writes");
        const uint64_t published = now_ns(CLOCK_MONOTONIC);
        submit(queue, commands, alloc.commandBufferCount, fence);
        complete(device, fence);
        const uint64_t completed = now_ns(CLOCK_MONOTONIC);
        check(vkResetFences(device, 1, &fence), "reset fence");
        require(memcmp(readback.data, input, Bytes) == 0, "GPU texture readback mismatch");
        if (sample >= 0)
            printf("cache-sample\t%d\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\n",
                sample + 1, write_end - write_start, (write_start - start) + (published - write_end),
                completed - published, completed - start);
    }

    free(input);
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyImage(device, image, NULL);
    vkFreeMemory(device, image_memory, NULL);
    release_buffer(device, readback);
    if (fd_access)
        munmap(staging.data, staging.length);
    else
        vkUnmapMemory(device, staging.memory);
    if (staging.window)
        OH_NativeWindow_DestroyNativeWindowBuffer(staging.window);
    vkDestroyBuffer(device, staging.buffer, NULL);
    vkFreeMemory(device, staging.memory, NULL);
    if (staging.native)
        OH_NativeBuffer_Unreference(staging.native);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    printf("cache-pass\t%s\tverified=%d\n", mode, Samples + Warmup);
    return EXIT_SUCCESS;
}
