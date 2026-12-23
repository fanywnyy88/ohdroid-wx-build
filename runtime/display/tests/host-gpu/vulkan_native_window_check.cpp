// SPDX-License-Identifier: GPL-2.0-or-later
#include "vulkan_native_window_check.hpp"

#include <hilog/log.h>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#define VK_USE_PLATFORM_OHOS
#include <vulkan/vulkan.h>

#include <array>
#include <cerrno>
#include <memory>
#include <unistd.h>

namespace {

constexpr std::uint32_t Width = 640;
constexpr std::uint32_t Height = 480;
constexpr unsigned Frames = 16;
constexpr std::uint64_t WaitNs = 2'000'000'000;
constexpr std::uint64_t Usage =
    NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_MEM_DMA;
constexpr auto AttachableUsage = Usage | NATIVEBUFFER_USAGE_CPU_READ;
constexpr auto ExternalType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
constexpr auto SyncType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
constexpr VkImageSubresourceRange Range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

#define LOG(...) OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UmlVulkanWindow", __VA_ARGS__)
#define VK_CHECK(call) if (!Check((call), #call)) return false

bool Check(VkResult result, const char *operation)
{
    if (result == VK_SUCCESS)
        return true;
    LOG("operation=%{public}s vk_result=%{public}d", operation, result);
    return false;
}

bool WindowCheck(int result, const char *operation)
{
    if (!result)
        return true;
    LOG("operation=%{public}s window_result=%{public}d", operation, result);
    return false;
}

struct Descriptor {
    int fd = -1;
    ~Descriptor()
    {
        if (fd >= 0)
            close(fd);
    }

    int take()
    {
        const int result = fd;
        fd = -1;
        return result;
    }
};

struct PresentBuffer {
    OHNativeWindow *window;
    OHNativeWindowBuffer *buffer = nullptr;
    Descriptor acquire;

    ~PresentBuffer()
    {
        if (buffer)
            OH_NativeWindow_NativeWindowAbortBuffer(window, buffer);
    }

    bool flush(Descriptor &ready)
    {
        const Region damage{};
        if (!WindowCheck(OH_NativeWindow_NativeWindowFlushBuffer(window, buffer, ready.take(), damage), "flush"))
            return false;
        buffer = nullptr;
        return true;
    }
};

struct Gpu {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkFence completion = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};
    PFN_vkGetNativeBufferPropertiesOHOS nativeProperties = nullptr;
    PFN_vkImportSemaphoreFdKHR importFence = nullptr;
    PFN_vkGetSemaphoreFdKHR exportFence = nullptr;

    ~Gpu()
    {
        if (completion)
            vkDestroyFence(device, completion, nullptr);
        if (pool)
            vkDestroyCommandPool(device, pool, nullptr);
        if (device)
            vkDestroyDevice(device, nullptr);
        if (instance)
            vkDestroyInstance(instance, nullptr);
    }

    bool init()
    {
        const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr,
            "UML NativeWindow image", 0, nullptr, 0, VK_API_VERSION_1_1};
        const VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
        VK_CHECK(vkCreateInstance(&create, nullptr, &instance));
        std::uint32_t count = 1;
        const auto enumerate = vkEnumeratePhysicalDevices(instance, &count, &physical);
        if ((enumerate != VK_SUCCESS && enumerate != VK_INCOMPLETE) || count == 0)
            return false;

        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical, &properties);
        LOG("device=%{public}s", properties.deviceName);
        std::array<VkQueueFamilyProperties, 32> families{};
        count = families.size();
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
        for (; family < count; ++family) {
            if (families[family].queueCount && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                break;
        }
        if (family == count)
            return false;
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);

        const VkPhysicalDeviceExternalSemaphoreInfo syncInfo{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, nullptr, SyncType};
        VkExternalSemaphoreProperties syncProperties{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        vkGetPhysicalDeviceExternalSemaphoreProperties(physical, &syncInfo, &syncProperties);
        constexpr auto both = VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT |
            VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT;
        LOG("sync_fd_features=%{public}x", syncProperties.externalSemaphoreFeatures);
        if ((syncProperties.externalSemaphoreFeatures & both) != both)
            return false;

        constexpr float priority = 1.0f;
        const VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0,
            family, 1, &priority};
        const char *extensions[]{VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
            VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME};
        const VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0,
            1, &queueInfo, 0, nullptr, 3, extensions, nullptr};
        VK_CHECK(vkCreateDevice(physical, &deviceInfo, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
        nativeProperties = reinterpret_cast<PFN_vkGetNativeBufferPropertiesOHOS>(
            vkGetDeviceProcAddr(device, "vkGetNativeBufferPropertiesOHOS"));
        importFence = reinterpret_cast<PFN_vkImportSemaphoreFdKHR>(
            vkGetDeviceProcAddr(device, "vkImportSemaphoreFdKHR"));
        exportFence = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(
            vkGetDeviceProcAddr(device, "vkGetSemaphoreFdKHR"));
        if (!nativeProperties || !importFence || !exportFence)
            return false;

        const VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
            VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
        VK_CHECK(vkCreateCommandPool(device, &poolInfo, nullptr, &pool));
        const VkCommandBufferAllocateInfo commandsInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
            pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK_CHECK(vkAllocateCommandBuffers(device, &commandsInfo, &commands));
        const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK_CHECK(vkCreateFence(device, &fenceInfo, nullptr, &completion));
        return true;
    }

    std::uint32_t memoryType(std::uint32_t bits) const
    {
        for (std::uint32_t type = 0; type < memory.memoryTypeCount; ++type) {
            if (bits & (1u << type))
                return type;
        }
        return UINT32_MAX;
    }
};

bool SupportsExternalImage(const Gpu &gpu, VkFormat format, VkImageUsageFlags usage, VkImageTiling tiling,
    VkExternalMemoryFeatureFlags required)
{
    const VkPhysicalDeviceExternalImageFormatInfo external{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, nullptr, ExternalType};
    const VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &external,
        format, VK_IMAGE_TYPE_2D, tiling, usage, 0};
    VkExternalImageFormatProperties io{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 result{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &io};
    const auto status = vkGetPhysicalDeviceImageFormatProperties2(gpu.physical, &info, &result);
    const auto features = io.externalMemoryProperties.externalMemoryFeatures;
    LOG("image_format format=%{public}u tiling=%{public}u usage=0x%{public}x vk_result=%{public}d external=0x%{public}x",
        format, tiling, usage, status, features);
    return status == VK_SUCCESS && (features & required) == required &&
        result.imageFormatProperties.maxExtent.width >= Width && result.imageFormatProperties.maxExtent.height >= Height;
}

struct Image {
    const Gpu &gpu;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer frame = VK_NULL_HANDLE;

    ~Image()
    {
        if (frame)
            vkDestroyFramebuffer(gpu.device, frame, nullptr);
        if (pass)
            vkDestroyRenderPass(gpu.device, pass, nullptr);
        if (view)
            vkDestroyImageView(gpu.device, view, nullptr);
        if (image)
            vkDestroyImage(gpu.device, image, nullptr);
        if (memory)
            vkFreeMemory(gpu.device, memory, nullptr);
    }

    bool init(VkFormat format, VkImageTiling tiling, VkImageUsageFlags usage, OH_NativeBuffer *native,
        const VkNativeBufferPropertiesOHOS *properties, bool exportable = false)
    {
        const VkExternalMemoryImageCreateInfo external{
            VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr, ExternalType};
        const VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, (native || exportable) ? &external : nullptr,
            0, VK_IMAGE_TYPE_2D, format, {Width, Height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
            tiling, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
        VK_CHECK(vkCreateImage(gpu.device, &create, nullptr, &image));
        const VkImportNativeBufferInfoOHOS import{
            VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, nullptr, native};
        const VkExportMemoryAllocateInfo exportInfo{
            VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, nullptr, ExternalType};
        const void *externalMemory = native ? static_cast<const void *>(&import) : static_cast<const void *>(&exportInfo);
        const VkMemoryDedicatedAllocateInfo dedicated{
            VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, externalMemory, image, VK_NULL_HANDLE};
        VkMemoryRequirements requirements{};
        if (properties) {
            requirements.size = properties->allocationSize;
            requirements.memoryTypeBits = properties->memoryTypeBits;
        } else {
            vkGetImageMemoryRequirements(gpu.device, image, &requirements);
        }
        const auto type = gpu.memoryType(requirements.memoryTypeBits);
        if (exportable || type == UINT32_MAX || requirements.size == 0)
            LOG("image_memory export=%{public}d allocation=%{public}llu memory_types=0x%{public}x",
                exportable, static_cast<unsigned long long>(requirements.size), requirements.memoryTypeBits);
        if (type == UINT32_MAX || (!exportable && requirements.size == 0))
            return false;
        // A dedicated export can let the driver determine the image's allocation size.
        const VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, (native || exportable) ? &dedicated : nullptr,
            requirements.size, type};
        VK_CHECK(vkAllocateMemory(gpu.device, &allocate, nullptr, &memory));
        VK_CHECK(vkBindImageMemory(gpu.device, image, memory, 0));
        if (!(usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            return true;
        const VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0,
            image, VK_IMAGE_VIEW_TYPE_2D, format, {}, Range};
        VK_CHECK(vkCreateImageView(gpu.device, &viewInfo, nullptr, &view));
        const VkAttachmentDescription attachment{0, format, VK_SAMPLE_COUNT_1_BIT,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color;
        const VkRenderPassCreateInfo passInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0,
            1, &attachment, 1, &subpass};
        VK_CHECK(vkCreateRenderPass(gpu.device, &passInfo, nullptr, &pass));
        const VkFramebufferCreateInfo frameInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0,
            pass, 1, &view, Width, Height, 1};
        VK_CHECK(vkCreateFramebuffer(gpu.device, &frameInfo, nullptr, &frame));
        return true;
    }
};

void Barrier(VkCommandBuffer commands, VkImage image, VkImageLayout before, VkImageLayout after,
    VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage, VkAccessFlags srcAccess, VkAccessFlags dstAccess,
    std::uint32_t srcQueue = VK_QUEUE_FAMILY_IGNORED, std::uint32_t dstQueue = VK_QUEUE_FAMILY_IGNORED)
{
    const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        srcAccess, dstAccess, before, after, srcQueue, dstQueue, image, Range};
    vkCmdPipelineBarrier(commands, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

void Draw(const Gpu &gpu, const Image &image, unsigned index)
{
    const VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        image.pass, image.frame, {{0, 0}, {Width, Height}}};
    vkCmdBeginRenderPass(gpu.commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
    const VkClearColorValue colors[]{{{1, 0, 0, 1}}, {{0, 1, 0, 1}}, {{0, 0, 1, 1}}, {{1, 1, 1, 1}}};
    for (unsigned band = 0; band < 4; ++band) {
        VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT};
        attachment.clearValue.color = colors[(band + index + 1) % 4];
        const VkClearRect stripe{{{static_cast<std::int32_t>(band * Width / 4), 0}, {Width / 4, Height}}, 0, 1};
        vkCmdClearAttachments(gpu.commands, 1, &attachment, 1, &stripe);
    }
    vkCmdEndRenderPass(gpu.commands);
}

struct Sync {
    const Gpu &gpu;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkSemaphore finished = VK_NULL_HANDLE;

    ~Sync()
    {
        if (finished)
            vkDestroySemaphore(gpu.device, finished, nullptr);
        if (acquired)
            vkDestroySemaphore(gpu.device, acquired, nullptr);
    }

    bool init(Descriptor &wait)
    {
        if (wait.fd >= 0) {
            const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VK_CHECK(vkCreateSemaphore(gpu.device, &semaphore, nullptr, &acquired));
            const VkImportSemaphoreFdInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, nullptr,
                acquired, VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, SyncType, wait.fd};
            VK_CHECK(gpu.importFence(gpu.device, &import));
            wait.take();
        }
        const VkExportSemaphoreCreateInfo external{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr, SyncType};
        const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &external};
        VK_CHECK(vkCreateSemaphore(gpu.device, &semaphore, nullptr, &finished));
        return true;
    }
};

bool Submit(const Gpu &gpu, PresentBuffer &present, const Image &dst, const Image *source,
    bool fresh, unsigned index, unsigned &releaseFds)
{
    const bool copy = source != nullptr;
    Sync sync{gpu};
    if (!sync.init(present.acquire))
        return false;
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK_CHECK(vkResetCommandBuffer(gpu.commands, 0));
    VK_CHECK(vkBeginCommandBuffer(gpu.commands, &begin));
    const VkPipelineStageFlags dstStage = copy ? VK_PIPELINE_STAGE_TRANSFER_BIT :
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkAccessFlags dstAccess = copy ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const VkImageLayout dstLayout = copy ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL :
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    Barrier(gpu.commands, dst.image, VK_IMAGE_LAYOUT_UNDEFINED, dstLayout,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, dstStage, 0, dstAccess,
        fresh ? VK_QUEUE_FAMILY_IGNORED : VK_QUEUE_FAMILY_FOREIGN_EXT, fresh ? VK_QUEUE_FAMILY_IGNORED : gpu.family);
    if (copy) {
        Barrier(gpu.commands, source->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        Draw(gpu, *source, index);
        Barrier(gpu.commands, source->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        const VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        const VkImageCopy region{layer, {}, layer, {}, {Width, Height, 1}};
        vkCmdCopyImage(gpu.commands, source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            dst.image, dstLayout, 1, &region);
    } else {
        Draw(gpu, dst, index);
    }
    Barrier(gpu.commands, dst.image, dstLayout, VK_IMAGE_LAYOUT_GENERAL,
        dstStage, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, dstAccess, 0, gpu.family, VK_QUEUE_FAMILY_FOREIGN_EXT);
    VK_CHECK(vkEndCommandBuffer(gpu.commands));
    VK_CHECK(vkResetFences(gpu.device, 1, &gpu.completion));
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr,
        sync.acquired ? 1u : 0u, sync.acquired ? &sync.acquired : nullptr, sync.acquired ? &dstStage : nullptr,
        1, &gpu.commands, 1, &sync.finished};
    VK_CHECK(vkQueueSubmit(gpu.queue, 1, &submit, gpu.completion));

    Descriptor ready;
    const VkSemaphoreGetFdInfoKHR get{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, sync.finished, SyncType};
    const bool exported = Check(gpu.exportFence(gpu.device, &get, &ready.fd), "export_sync_fd");
    releaseFds += ready.fd >= 0;
    const bool presented = exported && present.flush(ready);
    const auto completion = vkWaitForFences(gpu.device, 1, &gpu.completion, VK_TRUE, WaitNs);
    if (completion == VK_TIMEOUT)
        (void)vkQueueWaitIdle(gpu.queue);
    return Check(completion, "wait_render") && presented;
}

bool RenderFrame(const Gpu &gpu, OHNativeWindow *window, VulkanWindowProbeMode mode, unsigned index,
    std::array<std::uint32_t, Frames> &sequences, unsigned &acquireFds, unsigned &releaseFds)
{
    const bool copy = mode == VulkanWindowProbeMode::Copy;
    const auto tiling = mode == VulkanWindowProbeMode::Linear ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
    PresentBuffer present{window};
    if (!WindowCheck(OH_NativeWindow_NativeWindowRequestBuffer(window, &present.buffer, &present.acquire.fd), "request") ||
        !present.buffer)
        return false;
    const BufferHandle *handle = OH_NativeWindow_GetBufferHandleFromNative(present.buffer);
    OH_NativeBuffer *native = nullptr;
    if (!handle || handle->width != Width || handle->height != Height ||
        !WindowCheck(OH_NativeBuffer_FromNativeWindowBuffer(present.buffer, &native), "native_buffer") || !native)
        return false;
    sequences[index] = OH_NativeBuffer_GetSeqNum(native);
    VkNativeBufferFormatPropertiesOHOS format{VK_STRUCTURE_TYPE_NATIVE_BUFFER_FORMAT_PROPERTIES_OHOS};
    VkNativeBufferPropertiesOHOS properties{VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS, &format};
    VK_CHECK(gpu.nativeProperties(gpu.device, native, &properties));
    const auto usage = copy ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (index == 0) {
        LOG("native_image format=%{public}d vk_format=%{public}u stride=%{public}d size=%{public}d "
            "alloc=%{public}llu features=0x%{public}x memory_types=0x%{public}x",
            handle->format, format.format, handle->stride, handle->size,
            static_cast<unsigned long long>(properties.allocationSize), format.formatFeatures, properties.memoryTypeBits);
        if (format.format == VK_FORMAT_UNDEFINED || !SupportsExternalImage(gpu, format.format, usage, tiling, VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT))
            return false;
    }

    Image dst{gpu};
    Image source{gpu};
    if (!dst.init(format.format, tiling, usage, native, &properties) ||
        (copy && !source.init(format.format, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, nullptr, nullptr)))
        return false;
    if (tiling == VK_IMAGE_TILING_LINEAR) {
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout{};
        vkGetImageSubresourceLayout(gpu.device, dst.image, &subresource, &layout);
        if (index == 0)
            LOG("linear_layout pitch=%{public}llu offset=%{public}llu size=%{public}llu window_stride=%{public}d",
                static_cast<unsigned long long>(layout.rowPitch), static_cast<unsigned long long>(layout.offset),
                static_cast<unsigned long long>(layout.size), handle->stride);
        if (layout.offset != 0 || handle->stride <= 0 || layout.rowPitch != static_cast<std::uint32_t>(handle->stride))
            return false;
    }

    acquireFds += present.acquire.fd >= 0;
    return Submit(gpu, present, dst, copy ? &source : nullptr, false, index, releaseFds);
}


bool ReadQueueUsage(OHNativeWindow *window, std::int32_t &usage)
{
    // The consumer may add usage flags. A different usage causes the queue
    // to replace attached buffers when they are next requested.
    PresentBuffer sample{window};
    if (!WindowCheck(OH_NativeWindow_NativeWindowRequestBuffer(window, &sample.buffer, &sample.acquire.fd),
            "request_queue_config") || !sample.buffer)
        return false;
    const auto *handle = OH_NativeWindow_GetBufferHandleFromNative(sample.buffer);
    if (!handle || handle->usage > INT32_MAX || (handle->usage & AttachableUsage) != AttachableUsage)
        return false;
    usage = static_cast<std::int32_t>(handle->usage);
    if (!WindowCheck(OH_NativeWindow_NativeWindowDetachBuffer(window, sample.buffer), "detach_queue_config"))
        return false;
    sample.buffer = nullptr;
    LOG("external_queue_usage=%{public}d", usage);
    return true;
}

struct ExternalImage {
    explicit ExternalImage(const Gpu &gpu) : image{gpu} {}

    std::unique_ptr<OH_NativeBuffer, decltype(&OH_NativeBuffer_Unreference)> native{
        nullptr, OH_NativeBuffer_Unreference};
    Image image;
    std::unique_ptr<OHNativeWindowBuffer, decltype(&OH_NativeWindow_DestroyNativeWindowBuffer)> wrapper{
        nullptr, OH_NativeWindow_DestroyNativeWindowBuffer};

    bool init(const Gpu &gpu, bool allocate, std::int32_t nativeUsage)
    {
        constexpr auto format = VK_FORMAT_R8G8B8A8_UNORM;
        constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        constexpr auto tiling = VK_IMAGE_TILING_LINEAR;
        if (allocate) {
            // The window's producer maps buffers during attachment.
            const OH_NativeBuffer_Config config{Width, Height, NATIVEBUFFER_PIXEL_FMT_RGBA_8888, nativeUsage, 0};
            native.reset(OH_NativeBuffer_Alloc(&config));
            if (!native) {
                LOG("allocate_native_buffer=fail");
                return false;
            }
            VkNativeBufferFormatPropertiesOHOS nativeFormat{VK_STRUCTURE_TYPE_NATIVE_BUFFER_FORMAT_PROPERTIES_OHOS};
            VkNativeBufferPropertiesOHOS properties{VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS, &nativeFormat};
            VK_CHECK(gpu.nativeProperties(gpu.device, native.get(), &properties));
            if (nativeFormat.format != format || !image.init(format, tiling, usage, native.get(), &properties))
                return false;
        } else {
            if (!image.init(format, tiling, usage, nullptr, nullptr, true))
                return false;
            const auto getNative = reinterpret_cast<PFN_vkGetMemoryNativeBufferOHOS>(
                vkGetDeviceProcAddr(gpu.device, "vkGetMemoryNativeBufferOHOS"));
            if (!getNative) {
                LOG("vkGetMemoryNativeBufferOHOS=unavailable");
                return false;
            }
            const VkMemoryGetNativeBufferInfoOHOS get{
                VK_STRUCTURE_TYPE_MEMORY_GET_NATIVE_BUFFER_INFO_OHOS, nullptr, image.memory};
            OH_NativeBuffer *rawNative = nullptr;
            VK_CHECK(getNative(gpu.device, &get, &rawNative));
            if (!rawNative) {
                LOG("vkGetMemoryNativeBufferOHOS=no_buffer");
                return false;
            }
            native.reset(rawNative);
        }

        wrapper.reset(OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(native.get()));
        const auto *handle = wrapper ? OH_NativeWindow_GetBufferHandleFromNative(wrapper.get()) : nullptr;
        if (!handle) {
            LOG("wrap_native_buffer=fail window_buffer=%{public}d", wrapper != nullptr);
            return false;
        }
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        VkSubresourceLayout layout{};
        vkGetImageSubresourceLayout(gpu.device, image.image, &subresource, &layout);
        LOG("external_image mode=%{public}s sequence=%{public}u width=%{public}d height=%{public}d "
            "format=%{public}d stride=%{public}d size=%{public}d image_pitch=%{public}llu "
            "image_offset=%{public}llu usage=%{public}llu", allocate ? "allocate" : "export",
            OH_NativeBuffer_GetSeqNum(native.get()), handle->width, handle->height, handle->format,
            handle->stride, handle->size, static_cast<unsigned long long>(layout.rowPitch),
            static_cast<unsigned long long>(layout.offset), static_cast<unsigned long long>(handle->usage));
        return handle->width == Width && handle->height == Height && handle->format == NATIVEBUFFER_PIXEL_FMT_RGBA_8888 &&
            layout.offset == 0 && handle->stride > 0 && handle->size > 0 &&
            layout.rowPitch == static_cast<std::uint32_t>(handle->stride) &&
            layout.size <= static_cast<std::uint64_t>(handle->size);
    }
};

bool RunExternalProbe(const Gpu &gpu, OHNativeWindow *window, bool allocate)
{
    constexpr auto format = VK_FORMAT_R8G8B8A8_UNORM;
    constexpr auto usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    const auto feature = allocate ? VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT : VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
    if (!SupportsExternalImage(gpu, format, usage, VK_IMAGE_TILING_LINEAR, feature))
        return false;

    std::int32_t queueSize = 1;
    if (allocate &&
        !WindowCheck(OH_NativeWindow_NativeWindowHandleOpt(window, GET_BUFFERQUEUE_SIZE, &queueSize), "queue_size"))
        return false;
    if (queueSize < 1 || queueSize >= Frames) {
        LOG("external_queue_size=%{public}d", queueSize);
        return false;
    }

    std::int32_t nativeUsage = 0;
    if (allocate && !ReadQueueUsage(window, nativeUsage))
        return false;
    const unsigned poolSize = static_cast<unsigned>(queueSize);
    std::array<std::unique_ptr<ExternalImage>, Frames> images;
    unsigned acquireFds = 0, releaseFds = 0, frames = 0, reused = 0;
    const unsigned frameCount = allocate ? Frames : 1;
    for (; frames < frameCount; ++frames) {
        PresentBuffer present{window};
        ExternalImage *image = nullptr;
        const bool attached = frames < poolSize;
        if (attached) {
            images[frames] = std::make_unique<ExternalImage>(gpu);
            image = images[frames].get();
            if (!image->init(gpu, allocate, nativeUsage) ||
                !WindowCheck(OH_NativeWindow_NativeWindowAttachBuffer(window, image->wrapper.get()), "attach_external"))
                break;
            present.buffer = image->wrapper.get();
        } else {
            if (!WindowCheck(OH_NativeWindow_NativeWindowRequestBuffer(window, &present.buffer, &present.acquire.fd),
                    "request_external") || !present.buffer)
                break;
            OH_NativeBuffer *native = nullptr;
            if (!WindowCheck(OH_NativeBuffer_FromNativeWindowBuffer(present.buffer, &native), "reacquire_external") ||
                !native)
                break;
            const auto sequence = OH_NativeBuffer_GetSeqNum(native);
            for (unsigned i = 0; i < poolSize; ++i) {
                if (OH_NativeBuffer_GetSeqNum(images[i]->native.get()) == sequence) {
                    image = images[i].get();
                    break;
                }
            }
            if (!image) {
                const auto *handle = OH_NativeWindow_GetBufferHandleFromNative(present.buffer);
                LOG("external_buffer_replaced sequence=%{public}u usage=%{public}llu", sequence,
                    handle ? static_cast<unsigned long long>(handle->usage) : 0ull);
                break;
            }
        }
        acquireFds += present.acquire.fd >= 0;
        if (!Submit(gpu, present, image->image, nullptr, attached && !allocate, frames, releaseFds))
            break;
        reused += !attached;
    }
    const bool success = frames == frameCount && releaseFds == frames && (!allocate || (reused && acquireFds));
    LOG("UML_VULKAN_WINDOW_EXTERNAL_RESULT=%{public}s mode=%{public}s frames=%{public}u queue=%{public}u "
        "reused=%{public}u acquire_fds=%{public}u release_fds=%{public}u",
        success ? "pass" : "fail", allocate ? "allocate" : "export", frames, poolSize, reused, acquireFds, releaseFds);
    return success;
}

} // namespace

int CheckVulkanNativeWindow(std::uint64_t surfaceId, VulkanWindowProbeMode mode)
{
    OHNativeWindow *raw = nullptr;
    if (!WindowCheck(OH_NativeWindow_CreateNativeWindowFromSurfaceId(surfaceId, &raw), "create_window") || !raw)
        return -ENODEV;
    const std::unique_ptr<OHNativeWindow, decltype(&OH_NativeWindow_DestroyNativeWindow)> window(
        raw, OH_NativeWindow_DestroyNativeWindow);
    const auto usage = mode == VulkanWindowProbeMode::Allocate ? AttachableUsage : Usage;
    if (!WindowCheck(OH_NativeWindow_NativeWindowHandleOpt(raw, SET_BUFFER_GEOMETRY, Width, Height), "geometry") ||
        !WindowCheck(OH_NativeWindow_NativeWindowHandleOpt(raw, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_RGBA_8888), "format") ||
        !WindowCheck(OH_NativeWindow_NativeWindowHandleOpt(raw, SET_USAGE, usage), "usage"))
        return -EIO;
    Gpu gpu;
    if (!gpu.init())
        return -ENOTSUP;
    if (mode == VulkanWindowProbeMode::Export || mode == VulkanWindowProbeMode::Allocate)
        return RunExternalProbe(gpu, raw, mode == VulkanWindowProbeMode::Allocate) ? 0 : -EIO;

    std::array<std::uint32_t, Frames> sequences{};
    unsigned acquireFds = 0, releaseFds = 0, frames = 0;
    for (; frames < Frames; ++frames) {
        if (!RenderFrame(gpu, raw, mode, frames, sequences, acquireFds, releaseFds))
            break;
    }
    unsigned unique = 0;
    for (std::size_t i = 0; i < frames; ++i) {
        std::size_t earlier = 0;
        while (earlier != i && sequences[earlier] != sequences[i])
            ++earlier;
        unique += earlier == i;
    }
    const char *modes[]{"direct", "linear", "copy"};
    LOG("UML_VULKAN_WINDOW_RESULT mode=%{public}s frames=%{public}u buffers=%{public}u "
        "acquire_fds=%{public}u release_fds=%{public}u", modes[static_cast<unsigned>(mode)], frames, unique, acquireFds, releaseFds);
    return frames == Frames && unique > 1 && frames > unique && acquireFds && releaseFds ? 0 : -EIO;
}
