// SPDX-License-Identifier: GPL-2.0-or-later
#include "vulkan_blob_scanout.hpp"

#include <hilog/log.h>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#define VK_USE_PLATFORM_OHOS
#include <vulkan/vulkan.h>

#include <array>
#include <bit>
#include <cerrno>
#include <fcntl.h>
#include <new>

namespace uml::ohos {
namespace {

using uml::platform::UniqueDescriptor;
constexpr auto NativeMemory = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS;
constexpr auto SyncFd = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
constexpr auto Format = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkImageSubresourceRange ColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

bool check(VkResult result, const char *operation) noexcept
{
    if (result == VK_SUCCESS)
        return true;
    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLBlobScanout",
        "vulkan operation=%{public}s result=%{public}d", operation, result);
    return false;
}

#define SCANOUT_VK(call) if (!check((call), #call)) return false

struct WindowBuffer {
    OHNativeWindow *window = nullptr;
    OHNativeWindowBuffer *buffer = nullptr;

    ~WindowBuffer()
    {
        if (buffer)
            OH_NativeWindow_NativeWindowAbortBuffer(window, buffer);
        if (window)
            OH_NativeWindow_DestroyNativeWindow(window);
    }
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;

    void reset(VkDevice device) noexcept
    {
        if (image)
            vkDestroyImage(device, image, nullptr);
        if (memory)
            vkFreeMemory(device, memory, nullptr);
        *this = {};
    }
};

struct StoredFrame {
    VkDevice device;
    VkExtent2D extent;
    Image image;
    bool written = false;

    StoredFrame(VkDevice owner, VkExtent2D size) : device(owner), extent(size) {}
    ~StoredFrame() { image.reset(device); }
};

struct Copy {
    Image source;
    Image target;
    std::shared_ptr<StoredFrame> stored;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkSemaphore ready = VK_NULL_HANDLE;
    VkFence completed = VK_NULL_HANDLE;
    bool submitted = false;

    void reset(VkDevice device, VkCommandPool pool) noexcept
    {
        if (completed)
            vkDestroyFence(device, completed, nullptr);
        if (acquired)
            vkDestroySemaphore(device, acquired, nullptr);
        if (ready)
            vkDestroySemaphore(device, ready, nullptr);
        if (commands)
            vkFreeCommandBuffers(device, pool, 1, &commands);
        source.reset(device);
        target.reset(device);
        *this = {};
    }
};

void recordBarrier(VkCommandBuffer commands, VkImage image, VkImageLayout before, VkImageLayout after,
    VkPipelineStageFlags sourceStage, VkPipelineStageFlags targetStage, VkAccessFlags sourceAccess,
    VkAccessFlags targetAccess, std::uint32_t sourceQueue, std::uint32_t targetQueue)
{
    const VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, sourceAccess, targetAccess,
        before, after, sourceQueue, targetQueue, image, ColorRange};
    vkCmdPipelineBarrier(commands, sourceStage, targetStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

} // namespace

class VulkanBlobScanout::Device final {
public:
    ~Device()
    {
        if (device_) {
            (void)vkDeviceWaitIdle(device_);
            for (auto &copy : copies_)
                copy.reset(device_, pool_);
            stored_.reset();
            if (pool_)
                vkDestroyCommandPool(device_, pool_, nullptr);
            vkDestroyDevice(device_, nullptr);
        }
        if (instance_)
            vkDestroyInstance(instance_, nullptr);
    }

    bool init()
    {
        const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "UML blob scanout", 0,
            nullptr, 0, VK_API_VERSION_1_1};
        const VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
        SCANOUT_VK(vkCreateInstance(&create, nullptr, &instance_));
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        std::uint32_t count = 1;
        const auto result = vkEnumeratePhysicalDevices(instance_, &count, &physical);
        if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || !count)
            return false;
        vkGetPhysicalDeviceMemoryProperties(physical, &memory_);
        std::array<VkQueueFamilyProperties, 32> queues{};
        count = queues.size();
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.data());
        for (; queueFamily_ < count; ++queueFamily_) {
            if (queues[queueFamily_].queueCount && (queues[queueFamily_].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                break;
        }
        if (queueFamily_ == count)
            return false;

        constexpr float priority = 1.0f;
        const char *extensions[] = {VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME,
            VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME};
        const VkDeviceQueueCreateInfo request{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0,
            queueFamily_, 1, &priority};
        const VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &request, 0, nullptr,
            std::size(extensions), extensions, nullptr};
        SCANOUT_VK(vkCreateDevice(physical, &device, nullptr, &device_));
        vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
        properties_ = reinterpret_cast<PFN_vkGetNativeBufferPropertiesOHOS>(
            vkGetDeviceProcAddr(device_, "vkGetNativeBufferPropertiesOHOS"));
        importFence_ = reinterpret_cast<PFN_vkImportSemaphoreFdKHR>(
            vkGetDeviceProcAddr(device_, "vkImportSemaphoreFdKHR"));
        exportFence_ = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(
            vkGetDeviceProcAddr(device_, "vkGetSemaphoreFdKHR"));
        if (!properties_ || !importFence_ || !exportFence_)
            return false;
        const VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
            VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, queueFamily_};
        SCANOUT_VK(vkCreateCommandPool(device_, &pool, nullptr, &pool_));
        return true;
    }

    void discard() noexcept { stored_.reset(); }

    Extent replay(std::uint64_t surface)
    {
        if (!surface || !stored_)
            return {};
        const auto extent = stored_->extent;
        const auto result = present(surface, nullptr, extent.width, extent.height, nullptr);
        if (!result.displayed)
            return {};
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLBlobScanout", "venus_replay id=%{public}llu size=%{public}ux%{public}u",
            static_cast<unsigned long long>(surface), extent.width, extent.height);
        return {extent.width, extent.height};
    }

    Result present(std::uint64_t surface, OH_NativeBuffer *native, std::uint32_t width, std::uint32_t height,
        UniqueDescriptor *completed)
    {
        auto &copy = copies_[next_];
        if (copy.submitted && !check(vkWaitForFences(device_, 1, &copy.completed, VK_TRUE, 1'000'000'000),
                "retire_copy")) {
            return {EIO};
        }
        copy.reset(device_, pool_);

        copy.stored = native ? storageFor(width, height) : stored_;
        if (!copy.stored)
            return {ENOMEM};
        WindowBuffer window;
        UniqueDescriptor acquired;
        std::uint32_t targetSequence = 0;
        const bool hasTarget = surface && acquireTarget(surface, copy.target, window, acquired,
            width, height, targetSequence);
        if (!hasTarget) {
            copy.target.reset(device_);
            acquired.reset();
        }
        const bool waitedForTarget = acquired.get() >= 0;
        if ((native && !importImage(copy.source, native, width, height,
                           VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) ||
            (!native && !hasTarget) || !submit(copy, acquired)) {
            copy.reset(device_, pool_);
            return {EIO};
        }
        next_ = (next_ + 1) % copies_.size();
        if (native) {
            copy.stored->written = true;
            stored_ = copy.stored;
        }

        int readyFd = -1;
        const VkSemaphoreGetFdInfoKHR get{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, copy.ready, SyncFd};
        const bool exported = check(exportFence_(device_, &get, &readyFd), "export_copy_fence");
        UniqueDescriptor ready(readyFd);
        UniqueDescriptor sourceRead;
        if (completed && readyFd >= 0) {
            sourceRead.reset(hasTarget ? fcntl(readyFd, F_DUPFD_CLOEXEC, 0) : ready.release());
        }
        if (!exported || (native && (!completed || (hasTarget && readyFd >= 0 && sourceRead.get() < 0)))) {
            if (!check(vkWaitForFences(device_, 1, &copy.completed, VK_TRUE, UINT64_MAX), "wait_copy_fallback"))
                return {EIO};
        }
        if (completed)
            *completed = std::move(sourceRead);
        if (!hasTarget)
            return {};
        const Region damage{};
        if (OH_NativeWindow_NativeWindowFlushBuffer(window.window, window.buffer, ready.release(), damage)) {
            // Aborting returns the buffer to the queue, so finish any writes first.
            if (!check(vkWaitForFences(device_, 1, &copy.completed, VK_TRUE, UINT64_MAX), "wait_aborted_window"))
                return {EIO};
            return {};
        }
        window.buffer = nullptr;
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLBlobScanout",
            "gpu_copy target=%{public}u acquire_fd=%{public}d release_fd=%{public}d",
            targetSequence, waitedForTarget, readyFd >= 0);
        return {0, true};
    }

private:
    friend class VulkanBlobScanout::PrimeTexture::State;

    std::shared_ptr<StoredFrame> storageFor(std::uint32_t width, std::uint32_t height)
    {
        if (stored_ && stored_->extent.width == width && stored_->extent.height == height)
            return stored_;
        std::shared_ptr<StoredFrame> stored;
        try {
            stored = std::make_shared<StoredFrame>(device_, VkExtent2D{width, height});
        } catch (const std::bad_alloc &) {
            return {};
        }
        const VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, Format,
            {width, height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
        if (!check(vkCreateImage(device_, &imageInfo, nullptr, &stored->image.image), "create_stored_image"))
            return {};
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device_, stored->image.image, &requirements);
        for (std::uint32_t type = 0; type < memory_.memoryTypeCount; ++type) {
            if (!(requirements.memoryTypeBits & (1u << type)) ||
                !(memory_.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                continue;
            const VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
                requirements.size, type};
            if (check(vkAllocateMemory(device_, &allocate, nullptr, &stored->image.memory), "allocate_stored_image") &&
                check(vkBindImageMemory(device_, stored->image.image, stored->image.memory, 0), "bind_stored_image"))
                return stored;
            break;
        }
        return {};
    }

    bool acquireTarget(std::uint64_t surface, Image &target, WindowBuffer &window, UniqueDescriptor &acquired,
        std::uint32_t width, std::uint32_t height, std::uint32_t &sequence)
    {
        if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(surface, &window.window) || !window.window)
            return false;
        auto *raw = window.window;
        constexpr std::uint64_t usage = NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_HW_RENDER |
            NATIVEBUFFER_USAGE_MEM_DMA;
        if (OH_NativeWindow_NativeWindowHandleOpt(raw, SET_BUFFER_GEOMETRY, width, height) ||
            OH_NativeWindow_NativeWindowHandleOpt(raw, SET_FORMAT, NATIVEBUFFER_PIXEL_FMT_BGRA_8888) ||
            OH_NativeWindow_NativeWindowHandleOpt(raw, SET_USAGE, usage))
            return false;
        int acquire = -1;
        const int result = OH_NativeWindow_NativeWindowRequestBuffer(raw, &window.buffer, &acquire);
        acquired.reset(acquire);
        if (result || !window.buffer)
            return false;
        OH_NativeBuffer *native = nullptr;
        if (OH_NativeBuffer_FromNativeWindowBuffer(window.buffer, &native) || !native)
            return false;
        const auto *handle = OH_NativeWindow_GetBufferHandleFromNative(window.buffer);
        if (!handle || handle->width != width || handle->height != height)
            return false;
        sequence = OH_NativeBuffer_GetSeqNum(native);
        return importImage(target, native, width, height, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    }

    bool importImage(Image &result, OH_NativeBuffer *native, std::uint32_t width, std::uint32_t height,
        VkImageTiling tiling, VkImageUsageFlags usage, VkFormat pixelFormat = Format, std::uint32_t pitch = 0)
    {
        VkNativeBufferFormatPropertiesOHOS format{VK_STRUCTURE_TYPE_NATIVE_BUFFER_FORMAT_PROPERTIES_OHOS};
        VkNativeBufferPropertiesOHOS properties{VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS, &format};
        SCANOUT_VK(properties_(device_, native, &properties));
        if (format.format != pixelFormat || !properties.memoryTypeBits || !properties.allocationSize)
            return false;

        const VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
            nullptr, NativeMemory};
        const VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external, 0, VK_IMAGE_TYPE_2D, pixelFormat,
            {width, height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, tiling, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr,
            VK_IMAGE_LAYOUT_UNDEFINED};
        SCANOUT_VK(vkCreateImage(device_, &create, nullptr, &result.image));
        const VkImportNativeBufferInfoOHOS import{VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, nullptr, native};
        const VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &import,
            result.image, VK_NULL_HANDLE};
        const VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated,
            properties.allocationSize, static_cast<std::uint32_t>(std::countr_zero(properties.memoryTypeBits))};
        SCANOUT_VK(vkAllocateMemory(device_, &allocate, nullptr, &result.memory));
        SCANOUT_VK(vkBindImageMemory(device_, result.image, result.memory, 0));
        if (tiling == VK_IMAGE_TILING_LINEAR) {
            VkSubresourceLayout layout{};
            const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
            vkGetImageSubresourceLayout(device_, result.image, &subresource, &layout);
            const auto expectedPitch = pitch ? static_cast<VkDeviceSize>(pitch) : static_cast<VkDeviceSize>(width) * 4;
            if (layout.offset || layout.rowPitch != expectedPitch || layout.size < expectedPitch * height)
                return false;
        }
        return true;
    }

    bool submit(Copy &copy, UniqueDescriptor &acquire)
    {
        if (acquire.get() >= 0) {
            const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            SCANOUT_VK(vkCreateSemaphore(device_, &semaphore, nullptr, &copy.acquired));
            const VkImportSemaphoreFdInfoKHR info{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, nullptr,
                copy.acquired, VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, SyncFd, acquire.get()};
            SCANOUT_VK(importFence_(device_, &info));
            (void)acquire.release();
        }
        const VkExportSemaphoreCreateInfo exportInfo{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr, SyncFd};
        const VkSemaphoreCreateInfo ready{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &exportInfo};
        SCANOUT_VK(vkCreateSemaphore(device_, &ready, nullptr, &copy.ready));
        const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        SCANOUT_VK(vkCreateFence(device_, &fence, nullptr, &copy.completed));
        const VkCommandBufferAllocateInfo request{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
            pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        SCANOUT_VK(vkAllocateCommandBuffers(device_, &request, &copy.commands));
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
            VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        SCANOUT_VK(vkBeginCommandBuffer(copy.commands, &begin));

        constexpr VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto foreign = VK_QUEUE_FAMILY_FOREIGN_EXT;
        constexpr auto local = VK_QUEUE_FAMILY_IGNORED;
        constexpr auto top = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        constexpr auto bottom = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        constexpr auto general = VK_IMAGE_LAYOUT_GENERAL;
        constexpr auto src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        constexpr auto dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        constexpr auto read = VK_ACCESS_TRANSFER_READ_BIT;
        constexpr auto write = VK_ACCESS_TRANSFER_WRITE_BIT;
        const auto &stored = *copy.stored;
        const VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        const VkImageCopy region{layer, {}, layer, {}, {stored.extent.width, stored.extent.height, 1}};
        if (copy.source.image) {
            recordBarrier(copy.commands, copy.source.image, general, src, top, transfer,
                0, read, foreign, queueFamily_);
            // Serialize writes with reads and writes of the retained image on this queue.
            recordBarrier(copy.commands, stored.image.image, stored.written ? general : VK_IMAGE_LAYOUT_UNDEFINED,
                general, stored.written ? transfer : top, transfer, stored.written ? read | write : 0,
                write, local, local);
            vkCmdCopyImage(copy.commands, copy.source.image, src, stored.image.image, general, 1, &region);
            recordBarrier(copy.commands, copy.source.image, src, general, transfer, bottom,
                read, 0, queueFamily_, foreign);
        }
        if (copy.target.image) {
            recordBarrier(copy.commands, stored.image.image, general, general, transfer, transfer,
                write, read, local, local);
            recordBarrier(copy.commands, copy.target.image, VK_IMAGE_LAYOUT_UNDEFINED, dst, top, transfer,
                0, write, foreign, queueFamily_);
            vkCmdCopyImage(copy.commands, stored.image.image, general, copy.target.image, dst, 1, &region);
            recordBarrier(copy.commands, copy.target.image, dst, general, transfer, bottom,
                write, 0, queueFamily_, foreign);
        }
        SCANOUT_VK(vkEndCommandBuffer(copy.commands));
        const VkSubmitInfo submission{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr,
            copy.acquired ? 1u : 0u, copy.acquired ? &copy.acquired : nullptr, copy.acquired ? &transfer : nullptr,
            1, &copy.commands, 1, &copy.ready};
        SCANOUT_VK(vkQueueSubmit(queue_, 1, &submission, copy.completed));
        copy.submitted = true;
        return true;
    }

    VkInstance instance_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    std::uint32_t queueFamily_ = 0;
    PFN_vkGetNativeBufferPropertiesOHOS properties_ = nullptr;
    PFN_vkImportSemaphoreFdKHR importFence_ = nullptr;
    PFN_vkGetSemaphoreFdKHR exportFence_ = nullptr;
    VkPhysicalDeviceMemoryProperties memory_{};
    std::shared_ptr<StoredFrame> stored_;
    std::array<Copy, 3> copies_{};
    std::size_t next_ = 0;
};

class VulkanBlobScanout::PrimeTexture::State final {
public:
    State(std::shared_ptr<Device> device, Extent extent, LinearBuffer layout)
        : device_(std::move(device)), extent_(extent), layout_(layout) {}

    ~State()
    {
        const auto vk = device_->device_;
        if (submitted_)
            (void)vkWaitForFences(vk, 1, &completed_, VK_TRUE, UINT64_MAX);
        if (command_)
            vkFreeCommandBuffers(vk, device_->pool_, 1, &command_);
        if (completed_)
            vkDestroyFence(vk, completed_, nullptr);
        if (ready_)
            vkDestroySemaphore(vk, ready_, nullptr);
        for (const auto wait : wait_) {
            if (wait)
                vkDestroySemaphore(vk, wait, nullptr);
        }
        image_.reset(vk);
        if (buffer_)
            vkDestroyBuffer(vk, buffer_, nullptr);
        if (bufferMemory_)
            vkFreeMemory(vk, bufferMemory_, nullptr);
        if (target_)
            OH_NativeBuffer_Unreference(target_);
        if (source_)
            OH_NativeBuffer_Unreference(source_);
    }

    bool init(OH_NativeBuffer *source, bool bgra)
    {
        const auto vk = device_->device_;
        if (OH_NativeBuffer_Reference(source))
            return false;
        source_ = source;
        if (!importBuffer())
            return false;

        constexpr auto usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE |
            NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_MEM_DMA;
        OH_NativeBuffer_Config config{static_cast<std::int32_t>(extent_.width), static_cast<std::int32_t>(extent_.height),
            bgra ? NATIVEBUFFER_PIXEL_FMT_BGRA_8888 : NATIVEBUFFER_PIXEL_FMT_RGBA_8888, usage, 0};
        target_ = OH_NativeBuffer_Alloc(&config);
        if (!target_)
            return false;
        OH_NativeBuffer_GetConfig(target_, &config);
        const auto format = bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        if (config.stride <= 0 ||
            !device_->importImage(image_, target_, extent_.width, extent_.height, VK_IMAGE_TILING_LINEAR,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, format, config.stride))
            return false;

        const VkExportSemaphoreCreateInfo external{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr, SyncFd};
        const VkSemaphoreCreateInfo ready{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &external};
        SCANOUT_VK(vkCreateSemaphore(vk, &ready, nullptr, &ready_));
        const VkSemaphoreCreateInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto &entry : wait_) {
            SCANOUT_VK(vkCreateSemaphore(vk, &wait, nullptr, &entry));
        }
        const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        SCANOUT_VK(vkCreateFence(vk, &fence, nullptr, &completed_));
        const VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
            device_->pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        SCANOUT_VK(vkAllocateCommandBuffers(vk, &command, &command_));
        return true;
    }

    OH_NativeBuffer *image() const noexcept { return target_; }

    bool copy(UniqueDescriptor producer, UniqueDescriptor reader, UniqueDescriptor &ready)
    {
        ready.reset();
        const auto vk = device_->device_;
        if (submitted_) {
            SCANOUT_VK(vkWaitForFences(vk, 1, &completed_, VK_TRUE, 1'000'000'000));
            submitted_ = false;
            SCANOUT_VK(vkResetFences(vk, 1, &completed_));
        }

        std::array<VkSemaphore, 2> waits{};
        std::uint32_t count = 0;
        for (auto *fd : {&producer, &reader}) {
            if (fd->get() < 0)
                continue;
            const VkImportSemaphoreFdInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
                nullptr, wait_[count], VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, SyncFd, fd->get()};
            SCANOUT_VK(device_->importFence_(vk, &import));
            (void)fd->release();
            waits[count] = wait_[count];
            ++count;
        }

        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
            VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        SCANOUT_VK(vkResetCommandBuffer(command_, 0));
        SCANOUT_VK(vkBeginCommandBuffer(command_, &begin));
        recordCopy();
        SCANOUT_VK(vkEndCommandBuffer(command_));
        constexpr std::array<VkPipelineStageFlags, 2> stages{
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT};
        const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, count, waits.data(), stages.data(),
            1, &command_, 1, &ready_};
        SCANOUT_VK(vkQueueSubmit(device_->queue_, 1, &submit, completed_));
        submitted_ = true;
        copied_ = true;

        int fd = -1;
        const VkSemaphoreGetFdInfoKHR get{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, ready_, SyncFd};
        SCANOUT_VK(device_->exportFence_(vk, &get, &fd));
        ready.reset(fd);
        return true;
    }

private:
    bool importBuffer()
    {
        const auto vk = device_->device_;
        VkNativeBufferPropertiesOHOS properties{VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS};
        SCANOUT_VK(device_->properties_(vk, source_, &properties));
        if (layout_.size > properties.allocationSize)
            return false;
        const VkExternalMemoryBufferCreateInfo external{
            VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, NativeMemory};
        const VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &external, 0, layout_.size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
        SCANOUT_VK(vkCreateBuffer(vk, &create, nullptr, &buffer_));
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(vk, buffer_, &requirements);
        const auto types = requirements.memoryTypeBits & properties.memoryTypeBits;
        if (!types || requirements.size > properties.allocationSize)
            return false;
        const VkImportNativeBufferInfoOHOS import{VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, nullptr, source_};
        const VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &import,
            VK_NULL_HANDLE, buffer_};
        const VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated,
            properties.allocationSize, static_cast<std::uint32_t>(std::countr_zero(types))};
        SCANOUT_VK(vkAllocateMemory(vk, &allocate, nullptr, &bufferMemory_));
        SCANOUT_VK(vkBindBufferMemory(vk, buffer_, bufferMemory_, 0));
        return true;
    }

    void recordCopy()
    {
        constexpr auto transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto top = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        constexpr auto bottom = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
        constexpr auto general = VK_IMAGE_LAYOUT_GENERAL;
        constexpr auto dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        constexpr auto foreign = VK_QUEUE_FAMILY_FOREIGN_EXT;
        constexpr auto ignored = VK_QUEUE_FAMILY_IGNORED;
        const auto family = device_->queueFamily_;
        const VkBufferMemoryBarrier acquire{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr,
            0, VK_ACCESS_TRANSFER_READ_BIT, foreign, family, buffer_, 0, VK_WHOLE_SIZE};
        vkCmdPipelineBarrier(command_, top, transfer, 0, 0, nullptr, 1, &acquire, 0, nullptr);
        recordBarrier(command_, image_.image, copied_ ? general : VK_IMAGE_LAYOUT_UNDEFINED, dst, top, transfer,
            0, VK_ACCESS_TRANSFER_WRITE_BIT, copied_ ? foreign : ignored, copied_ ? family : ignored);
        const VkBufferImageCopy pixels{layout_.offset, layout_.stride / 4, 0,
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {extent_.width, extent_.height, 1}};
        vkCmdCopyBufferToImage(command_, buffer_, image_.image, dst, 1, &pixels);
        recordBarrier(command_, image_.image, dst, general, transfer, bottom, VK_ACCESS_TRANSFER_WRITE_BIT,
            0, family, foreign);
        const VkBufferMemoryBarrier release{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_READ_BIT, 0, family, foreign, buffer_, 0, VK_WHOLE_SIZE};
        vkCmdPipelineBarrier(command_, transfer, bottom, 0, 0, nullptr, 1, &release, 0, nullptr);
    }

    std::shared_ptr<Device> device_;
    Extent extent_;
    LinearBuffer layout_;
    OH_NativeBuffer *source_ = nullptr;
    OH_NativeBuffer *target_ = nullptr;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory bufferMemory_ = VK_NULL_HANDLE;
    Image image_;
    std::array<VkSemaphore, 2> wait_{};
    VkSemaphore ready_ = VK_NULL_HANDLE;
    VkFence completed_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    bool copied_ = false;
    bool submitted_ = false;
};

VulkanBlobScanout::VulkanBlobScanout() = default;
VulkanBlobScanout::~VulkanBlobScanout() = default;

VulkanBlobScanout::PrimeTexture::PrimeTexture(std::unique_ptr<State> state) : state_(std::move(state)) {}
VulkanBlobScanout::PrimeTexture::~PrimeTexture() = default;

OH_NativeBuffer *VulkanBlobScanout::PrimeTexture::image() const noexcept
{
    return state_->image();
}

bool VulkanBlobScanout::PrimeTexture::copy(UniqueDescriptor producer, UniqueDescriptor reader, UniqueDescriptor &ready)
{
    if (failed_) {
        ready.reset();
        return false;
    }
    failed_ = !state_->copy(std::move(producer), std::move(reader), ready);
    return !failed_;
}

void VulkanBlobScanout::reset() noexcept
{
    device_.reset();
}

void VulkanBlobScanout::discard() noexcept
{
    if (device_)
        device_->discard();
}

VulkanBlobScanout::Extent VulkanBlobScanout::replay(std::uint64_t surfaceId)
{
    return device_ ? device_->replay(surfaceId) : Extent{};
}

VulkanBlobScanout::Result VulkanBlobScanout::present(std::uint64_t surfaceId, OH_NativeBuffer *source,
    std::uint32_t width, std::uint32_t height, UniqueDescriptor *completed)
{
    if (const int error = ensureDevice())
        return {error};
    return device_->present(surfaceId, source, width, height, completed);
}

int VulkanBlobScanout::ensureDevice()
{
    if (!device_) {
        std::shared_ptr<Device> device;
        try {
            device = std::make_shared<Device>();
        } catch (const std::bad_alloc &) {
            return ENOMEM;
        }
        if (!device->init())
            return ENOTSUP;
        device_ = std::move(device);
    }
    return 0;
}

std::unique_ptr<VulkanBlobScanout::PrimeTexture> VulkanBlobScanout::createPrimeTexture(
    OH_NativeBuffer *source, Extent extent, LinearBuffer layout, bool bgra)
{
    if (!source || !extent.width || !extent.height || extent.width > INT32_MAX || extent.height > INT32_MAX ||
        layout.stride % 4 || layout.offset % 4 || layout.stride / 4 < extent.width)
        return {};
    const auto lastRow = layout.offset + static_cast<std::uint64_t>(extent.height - 1) * layout.stride;
    if (lastRow + static_cast<std::uint64_t>(extent.width) * 4 > layout.size || ensureDevice())
        return {};
    auto state = std::unique_ptr<PrimeTexture::State>(new (std::nothrow) PrimeTexture::State(device_, extent, layout));
    if (!state || !state->init(source, bgra))
        return {};
    return std::unique_ptr<PrimeTexture>(new (std::nothrow) PrimeTexture(std::move(state)));
}

} // namespace uml::ohos
