// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpu_virgl.hpp"
#include "gpu_2d.hpp"
#include "gpu_fences.hpp"
#include "display/frame_channel.hpp"
#include "display/virgl_egl.h"
#include "display/virgl_scanout.hpp"
#include "protocol.hpp"
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
#include "display/vulkan_blob_scanout.hpp"
#include <EGL/eglext.h>
#endif
#include "vhost_user_device.hpp"
#include <GLES3/gl3.h>
#ifdef UML_OHOS_VIRTIO_VENUS
#include "memory/gpu_buffer_backing.hpp"
#include "memory/ram_backing.h"
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#define VK_USE_PLATFORM_OHOS
#include <vulkan/vulkan.h>
#include <sys/stat.h>
#endif

#include <hilog/log.h>
#include <poll.h>
#include <sys/uio.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>

#include "virgl_hw.h"

namespace uml::ohos {
namespace {

using namespace uml::virtio;
using namespace uml::gpu::protocol;

constexpr std::array Capsets{
    virglCapsetId, virgl2CapsetId,
#ifdef UML_OHOS_VIRTIO_VENUS
    venusCapsetId,
#endif
};
constexpr std::size_t MaxBackingEntries = 65536;
constexpr std::size_t MaxCommandBytes = 4 * 1024 * 1024;
// The renderer's largest texture dimension. A classic resource beyond it is
// a linear buffer the guest reads and writes itself (the image's minigbm
// keeps CPU-accessed buffers classic: p0014, share-GPU-buffers-as-blob-
// resources.patch), and the device tracks it without asking the renderer for
// a texture it refuses. The limit is the renderer's for textures only: a
// PIPE_BUFFER resource states its byte size in width and the renderer sizes
// it without that limit, so the check must not claim one.
constexpr std::uint32_t MaxRendererDimension = 16384;
// virgl's PIPE_BUFFER texture target.
constexpr std::uint32_t TargetBuffer = 0;
// VIRTIO_GPU_F_UML_VIRGL_SCANOUT_FENCE in the UML guest driver.
constexpr std::uint64_t VirtioGpuFeatureUmlVirglScanoutFence = std::uint64_t{1} << 25;
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
// VIRTIO_GPU_F_UML_SCANOUT_FENCE in the UML guest driver.
constexpr std::uint64_t VirtioGpuFeatureUmlScanoutFence = std::uint64_t{1} << 24;
// VIRTIO_GPU_F_UML_PRIME_FENCE in the UML guest driver.
constexpr std::uint64_t VirtioGpuFeatureUmlPrimeFence = std::uint64_t{1} << 26;
#endif
#ifdef UML_OHOS_VIRTIO_VENUS
constexpr std::size_t MaxBlobResources = 512;
#endif

GpuControlHeader replyHeader(GpuControlHeader header, GpuResponse result)
{
    header.type = static_cast<std::uint32_t>(result);
    header.flags &= gpuFlagFence | gpuFlagInfoRingIndex;
    header.fenceId = header.flags & gpuFlagFence ? header.fenceId : 0;
    header.ringIndex = header.flags & gpuFlagInfoRingIndex ? header.ringIndex : 0;
    header.padding = {};
    return header;
}

bool fits(GpuRectangle area, std::uint32_t width, std::uint32_t height)
{
    return area.width && area.height && area.x < width && area.y < height &&
        area.width <= width - area.x && area.height <= height - area.y;
}

bool scanoutTexture(const GpuResourceCreate3d &args)
{
    // PIPE_TEXTURE_2D from the Virgl resource creation ABI.
    if (args.target != 2 || args.depth != 1 || args.arraySize != 1 || args.sampleCount > 1)
        return false;
    switch (args.format) {
    case VIRGL_FORMAT_B8G8R8A8_UNORM:
    case VIRGL_FORMAT_B8G8R8X8_UNORM:
    case VIRGL_FORMAT_R8G8B8A8_UNORM:
    case VIRGL_FORMAT_R8G8B8X8_UNORM:
        return true;
    default:
        return false;
    }
}

#ifdef UML_OHOS_VIRTIO_VENUS
using NativeBufferRef = std::unique_ptr<OH_NativeBuffer, decltype(&OH_NativeBuffer_Unreference)>;
using NativeWindowBufferRef =
    std::unique_ptr<OHNativeWindowBuffer, decltype(&OH_NativeWindow_DestroyNativeWindowBuffer)>;

NativeBufferRef getNativeMemory(void *device, std::uint64_t memory)
{
    const auto vkDevice = static_cast<VkDevice>(device);
    const auto getNative = reinterpret_cast<PFN_vkGetMemoryNativeBufferOHOS>(
        vkGetDeviceProcAddr(vkDevice, "vkGetMemoryNativeBufferOHOS"));
    OH_NativeBuffer *buffer = nullptr;
    if (getNative) {
        const VkMemoryGetNativeBufferInfoOHOS info{
            VK_STRUCTURE_TYPE_MEMORY_GET_NATIVE_BUFFER_INFO_OHOS, nullptr,
            reinterpret_cast<VkDeviceMemory>(memory)
        };
        const auto result = getNative(vkDevice, &info, &buffer);
        if (result != VK_SUCCESS) {
            OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLVirgl", "native_memory_export result=%{public}d", result);
            buffer = nullptr;
        }
    }
    return {buffer, OH_NativeBuffer_Unreference};
}

NativeWindowBufferRef wrapNativeMemory(OH_NativeBuffer *native)
{
    return {native ? OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(native) : nullptr,
        OH_NativeWindow_DestroyNativeWindowBuffer};
}

int exportNativeBuffer(OH_NativeBuffer *native, std::uint64_t size)
{
    const auto window = wrapNativeMemory(native);
    const auto *handle = window ? OH_NativeWindow_GetBufferHandleFromNative(window.get()) : nullptr;
    if (!handle || handle->size <= 0 || size > static_cast<std::uint64_t>(handle->size))
        return -1;
    return fcntl(handle->fd, F_DUPFD_CLOEXEC, 0);
}

int exportNativeMemory(void *device, std::uint64_t memory, std::uint64_t size)
{
    const auto native = getNativeMemory(device, memory);
    return exportNativeBuffer(native.get(), size);
}

#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
struct NativeImageMemory {
    NativeImageMemory(NativeBufferRef buffer, std::uint32_t width, std::uint32_t height,
        std::uint32_t pitch, std::uint32_t format, std::uint64_t size)
        : native(std::move(buffer)), import{VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, nullptr, native.get()},
          width(width), height(height), pitch(pitch), format(format), size(size)
    {
    }

    NativeBufferRef native;
    VkImportNativeBufferInfoOHOS import;
    const std::uint32_t width;
    const std::uint32_t height;
    const std::uint32_t pitch;
    const std::uint32_t format;
    const std::uint64_t size;
};

using NativeImageLease = std::shared_ptr<const NativeImageMemory>;

struct NativeEglImage {
    EGLDisplay display;
    PFNEGLDESTROYIMAGEKHRPROC destroy;
    NativeImageLease source;
    NativeWindowBufferRef window;
    std::unique_ptr<VulkanBlobScanout::PrimeTexture> texture;
    EGLImageKHR image = EGL_NO_IMAGE_KHR;
    uml::platform::UniqueDescriptor lastRead{};
    std::uint64_t copies = 0;

    ~NativeEglImage()
    {
        if (image != EGL_NO_IMAGE_KHR)
            destroy(display, image);
    }

    bool refresh()
    {
        if (eglGetCurrentContext() == EGL_NO_CONTEXT)
            return false;
        uml::platform::UniqueDescriptor ready;
        if (!texture->copy({}, std::move(lastRead), ready) || !waitGlFence(display, std::move(ready))) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                "prime_texture refresh_failed copies=%{public}llu",
                static_cast<unsigned long long>(copies));
            return false;
        }
        ++copies;
        if (copies <= 3 || copies % 256 == 0)
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl", "prime_texture copies=%{public}llu",
                static_cast<unsigned long long>(copies));
        return true;
    }

    void finishRead()
    {
        lastRead = captureGlFence(display, true);
    }
};

bool queryNativeImage(void *device, OH_NativeBuffer *buffer, std::uint32_t format,
    VkNativeBufferPropertiesOHOS &properties)
{
    const auto vkDevice = static_cast<VkDevice>(device);
    const auto query = reinterpret_cast<PFN_vkGetNativeBufferPropertiesOHOS>(
        vkGetDeviceProcAddr(vkDevice, "vkGetNativeBufferPropertiesOHOS"));
    VkNativeBufferFormatPropertiesOHOS nativeFormat{VK_STRUCTURE_TYPE_NATIVE_BUFFER_FORMAT_PROPERTIES_OHOS};
    properties = {VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS, &nativeFormat};
    const bool valid = query && query(vkDevice, buffer, &properties) == VK_SUCCESS &&
        nativeFormat.format == format && properties.memoryTypeBits;
    properties.pNext = nullptr;
    return valid;
}

bool retainNativeImage(NativeImageLease image, std::uint32_t memoryTypes, virgl_renderer_image_memory *result)
{
    auto *lease = new (std::nothrow) NativeImageLease(std::move(image));
    if (!lease)
        return false;
    const auto &memory = **lease;
    *result = {lease, &memory.import, memory.size, memoryTypes, memory.pitch};
    return true;
}

bool allocateNativeImage(void *device, std::uint32_t format, std::uint32_t width, std::uint32_t height,
    virgl_renderer_image_memory *result)
{
    if (!width || !height || width > INT32_MAX || height > INT32_MAX ||
        (format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_R8G8B8A8_UNORM))
        return false;
    const auto pixelFormat = format == VK_FORMAT_B8G8R8A8_UNORM ?
        NATIVEBUFFER_PIXEL_FMT_BGRA_8888 : NATIVEBUFFER_PIXEL_FMT_RGBA_8888;
    constexpr auto usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE |
        NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_MEM_DMA;
    const OH_NativeBuffer_Config config{static_cast<std::int32_t>(width), static_cast<std::int32_t>(height),
        pixelFormat, usage, 0};
    NativeBufferRef native(OH_NativeBuffer_Alloc(&config), OH_NativeBuffer_Unreference);
    if (!native)
        return false;
    const auto window = wrapNativeMemory(native.get());
    const auto *handle = window ? OH_NativeWindow_GetBufferHandleFromNative(window.get()) : nullptr;
    VkNativeBufferPropertiesOHOS properties{};
    if (!handle || handle->width != config.width || handle->height != config.height || handle->format != pixelFormat ||
        handle->stride <= 0 || handle->stride / 4 < config.width || handle->size <= 0 ||
        !queryNativeImage(device, native.get(), format, properties) ||
        properties.allocationSize > static_cast<std::uint64_t>(handle->size) ||
        properties.allocationSize < static_cast<std::uint64_t>(handle->stride) * height)
        return false;

    const auto pitch = static_cast<std::uint32_t>(handle->stride);
    try {
        auto image = std::make_shared<NativeImageMemory>(std::move(native), width, height, pitch, format,
            properties.allocationSize);
        if (!retainNativeImage(std::move(image), properties.memoryTypeBits, result))
            return false;
    } catch (const std::bad_alloc &) {
        return false;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl",
        "native_image_allocation width=%{public}u height=%{public}u format=%{public}u stride=%{public}u bytes=%{public}llu",
        width, height, format, pitch, static_cast<unsigned long long>(properties.allocationSize));
    return true;
}

void checkNativeImage(void *allocation)
{
    const auto &image = **static_cast<const NativeImageLease *>(allocation);
    OH_NativeBuffer_Config config{};
    OH_NativeBuffer_GetConfig(image.native.get(), &config);
    void *mapped = nullptr;
    if (config.width <= 0 || config.height <= 0 || config.stride <= 0 ||
        OH_NativeBuffer_Map(image.native.get(), &mapped) != 0 || !mapped)
        return;
    const auto *pixels = static_cast<const std::uint8_t *>(mapped);
    std::uint32_t first = 0, last = 0;
    std::memcpy(&first, pixels, sizeof(first));
    std::memcpy(&last, pixels + static_cast<std::size_t>(config.height - 1) * config.stride +
        static_cast<std::size_t>(config.width - 1) * sizeof(last), sizeof(last));
    const int unmap = OH_NativeBuffer_Unmap(image.native.get());
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl",
        "native_image_pixels format=%{public}d first=%{public}08x last=%{public}08x unmap=%{public}d",
        config.format, first, last, unmap);
}

void releaseNativeImage(void *allocation)
{
    delete static_cast<NativeImageLease *>(allocation);
}
#endif

constexpr virgl_renderer_native_memory NativeMemoryExport{
    VK_OHOS_EXTERNAL_MEMORY_EXTENSION_NAME, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OH_NATIVE_BUFFER_BIT_OHOS,
    hostVisibleSharedMemoryAlignment, exportNativeMemory,
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
    allocateNativeImage, nullptr, releaseNativeImage, checkNativeImage, nullptr, nullptr, nullptr, nullptr
#else
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
#endif
};
#endif

class VirglGpuProbe final : public VhostUserDevice {
public:
    VirglGpuProbe(const char *cacheDir, int pixels, int notifications, ScanoutExtent extent, std::uint32_t displayDpi)
        : scanout_(makeVirtioGpu2d(pixels, notifications, extent.width, extent.height, displayDpi)),
          fences_(scanout_->eventDescriptor())
#ifdef UML_OHOS_VIRTIO_VENUS
          , cacheDir_(cacheDir)
#endif
    {
        (void)cacheDir;
        display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display_ == EGL_NO_DISPLAY || !eglInitialize(display_, nullptr, nullptr))
            throw std::runtime_error("Virgl probe EGL initialization failed");
        if (!uml_virgl_egl_init(&egl_, display_, true)) {
            eglTerminate(display_);
            throw std::runtime_error("Virgl probe GLES pbuffer creation failed");
        }
        callbacks_.version = 3;
        callbacks_.create_gl_context = createContext;
        callbacks_.destroy_gl_context = destroyContext;
        callbacks_.make_current = makeCurrent;
        callbacks_.write_fence = globalFence;
        callbacks_.write_context_fence = contextFence;
        virgl_set_log_callback(logRenderer, nullptr, nullptr);
        int flags = VIRGL_RENDERER_USE_GLES;
#ifdef UML_OHOS_VIRTIO_VENUS
        std::uint32_t version = 0, size = 0;
        virgl_renderer_get_cap_set(venusCapsetId, &version, &size);
        if (!size) {
            virgl_set_log_callback(nullptr, nullptr, nullptr);
            uml_virgl_egl_destroy(&egl_);
            eglTerminate(display_);
            throw std::runtime_error("The renderer build has no Venus capset");
        }
        flags |= VIRGL_RENDERER_VENUS | VIRGL_RENDERER_RENDER_SERVER;
        virgl_renderer_set_in_process_shmem_allocator(allocateCommandMemory, this);
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        nativeMemory_.export_image_fd = exportNativeImage;
        nativeMemory_.image_export_data = this;
        nativeMemory_.acquire_image = acquireNativeImage;
        nativeMemory_.acquire_gl_image = acquireNativeEglImage;
        nativeMemory_.export_buffer_fd = exportPrimeBuffer;
#endif
        virgl_renderer_set_in_process_native_memory(&nativeMemory_);
#endif
        if (virgl_renderer_init(this, flags, &callbacks_)) {
#ifdef UML_OHOS_VIRTIO_VENUS
            virgl_renderer_set_in_process_native_memory(nullptr);
            virgl_renderer_set_in_process_shmem_allocator(nullptr, nullptr);
#endif
            virgl_set_log_callback(nullptr, nullptr, nullptr);
            uml_virgl_egl_destroy(&egl_);
            eglTerminate(display_);
            throw std::runtime_error("Virgl probe vrend initialization failed");
        }
        reportHostGl();
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl", "renderer_ready");
    }

    ~VirglGpuProbe() override
    {
        virglScanout_.reset();
        virgl_renderer_cleanup(this);
#ifdef UML_OHOS_VIRTIO_VENUS
        virgl_renderer_set_in_process_native_memory(nullptr);
        virgl_renderer_set_in_process_shmem_allocator(nullptr, nullptr);
#endif
        virgl_set_log_callback(nullptr, nullptr, nullptr);
        uml_virgl_egl_destroy(&egl_);
        eglTerminate(display_);
    }

    const char *name() const noexcept override { return "OHOS Virtio-GPU Virgl probe"; }
    std::uint64_t features() const noexcept override
    {
        const auto base = scanout_->features() | virtioGpuFeatureVirgl | VirtioGpuFeatureUmlVirglScanoutFence;
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        return base | virtioGpuFeatureContextInit | virtioGpuFeatureResourceBlob |
            VirtioGpuFeatureUmlScanoutFence | VirtioGpuFeatureUmlPrimeFence;
#elif defined(UML_OHOS_VIRTIO_VENUS)
        return base | virtioGpuFeatureContextInit | virtioGpuFeatureResourceBlob;
#else
        return base;
#endif
    }
    std::size_t queueCount() const noexcept override { return scanout_->queueCount(); }
    int eventDescriptor() const noexcept override { return fences_.descriptor(); }

    bool keepsDeferredRequestsWhileDisabled() const noexcept override { return true; }
    bool keepsBlockedNotificationsPending() const noexcept override { return true; }

    bool retireDueWork() override
    {
        const auto now = GpuFences::Clock::now();
        if (fences_.rendererPollDue(now))
            pollRenderer(now, false);
        return fences_.hasCompletion();
    }

    void drainEventSource() override
    {
        const auto events = fences_.drainEvents();
        if (events.scanout) {
            const auto surface = scanout_->surfaceId();
            scanout_->drainEventSource();
            if (surface != scanout_->surfaceId()) {
                virglScanout_.detachWindow();
                virglScanout_.setRotation(scanout_->displayRotation());
                const auto frame = virglScanout_.replay(scanout_->surfaceId());
                if (frame.width)
                    scanout_->notifyNativeFrame(frame.width, frame.height);
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
                const auto nativeFrame = nativeScanout_.replay(scanout_->surfaceId());
                if (nativeFrame.width)
                    scanout_->notifyNativeFrame(nativeFrame.width, nativeFrame.height);
#endif
            }
        }
        if (events.timer)
            pollRenderer(GpuFences::Clock::now(), true);
    }

    bool takeQueueCompletion(VhostUserQueueCompletion &completion) override
    {
        return fences_.takeCompletion(completion);
    }

    std::vector<std::uint8_t> configuration() const override
    {
        auto config = fromBytes<GpuConfig>(scanout_->configuration());
        config.capsetCount = Capsets.size();
        return toBytes(config);
    }

    bool configChangePending() const noexcept override { return scanout_->configChangePending(); }
    bool claimConfigChange() noexcept override { return scanout_->claimConfigChange(); }
    void clearConfigChange() noexcept override { scanout_->clearConfigChange(); }

    void writeConfiguration(std::uint32_t offset, std::uint32_t flags,
        std::span<const std::uint8_t> value) override
    {
        scanout_->writeConfiguration(offset, flags, value);
    }

    void setGuestMapper(GuestMapper mapper) override
    {
        mapper_ = std::move(mapper);
        scanout_->setGuestMapper(mapper_);
    }

    void reset() noexcept override
    {
        // Every live renderer object is dropped here, and the guest keeps
        // its context ids across the reset only when it re-creates them.
        // Name what was lost so a later invalid-context reply can be traced.
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLVirgl", "device_reset contexts=%{public}zu resources=%{public}zu",
            contexts_.size(), resources_.size());
        clearVirglScanout();
        virglScanout_.reset();
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        clearNativeScanout();
        nativeScanout_.reset();
#endif
        virgl_renderer_reset();
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        {
            std::lock_guard lock(nativeImageMutex_);
            nativeImages_.clear();
            nativeBuffers_.clear();
        }
#endif
        fences_.reset();
        contexts_.clear();
#ifdef UML_OHOS_VIRTIO_VENUS
        memoryAction_.reset();
        pendingMap_.reset();
        blobs_.clear();
#endif
        resources_.clear();
        scanout_->reset();
    }

#ifdef UML_OHOS_VIRTIO_VENUS
    std::optional<VhostUserSharedMemoryRegion> sharedMemoryRegion() const noexcept override
    {
        return VhostUserSharedMemoryRegion{hostVisibleSharedMemoryRegionId, hostVisibleSharedMemoryRegionSize};
    }

    bool takeSharedMemoryAction(VhostUserSharedMemoryAction &action) override
    {
        if (!memoryAction_)
            return false;
        action = std::move(*memoryAction_);
        memoryAction_.reset();
        return true;
    }

    void completeSharedMemoryAction(std::uint64_t request, bool success) noexcept override
    {
        if (!pendingMap_ || pendingMap_->request != request)
            return;
        const auto completed = *pendingMap_;
        pendingMap_.reset();
        if (!success)
            return;
        if (completed.retire) {
            releaseBlob(completed.resource);
        } else {
            auto &blob = blobs_.at(completed.resource);
            blob.offset = completed.map ? std::optional{completed.offset} : std::nullopt;
        }
    }
#endif

    VhostUserQueueResult processQueue(std::uint32_t index, std::uint64_t requestId,
        std::span<const std::uint8_t> request, std::size_t capacity) override
    {
        if (index != gpuControlQueue || request.size() < sizeof(GpuControlHeader))
            return scanout_->processQueue(index, requestId, request, capacity);
        if (capacity < sizeof(GpuControlHeader))
            return {VhostUserQueueAction::complete, {}};
        const auto header = fromBytes<GpuControlHeader>(request);
        const auto command = static_cast<GpuCommand>(header.type);
        if (command == GpuCommand::getCapset || command == GpuCommand::getCapsetInfo)
            return {VhostUserQueueAction::complete, capset(header, command, request, capacity)};

        const bool fenced = header.flags & gpuFlagFence;
        if ((header.flags & gpuFlagInfoRingIndex) &&
            (!fenced || !(features() & virtioGpuFeatureContextInit) || !contexts_.contains(header.contextId) ||
             header.ringIndex >= venusContextRingCount))
            return {VhostUserQueueAction::complete, toBytes(replyHeader(header, GpuResponse::errorInvalidParameter))};
        if (fenced && fences_.full())
            return {VhostUserQueueAction::retry, {}};

        GpuResponse result = GpuResponse::errorInvalidParameter;
        switch (command) {
        case GpuCommand::contextCreate:
            if (request.size() == sizeof(GpuContextCreate))
                result = createGuestContext(fromBytes<GpuContextCreate>(request));
            break;
        case GpuCommand::contextDestroy:
            if (request.size() == sizeof(header) && contexts_.erase(header.contextId)) {
                virgl_renderer_context_destroy(header.contextId);
                fences_.forgetContext(header.contextId);
                result = GpuResponse::okNoData;
            }
            break;
        case GpuCommand::contextAttachResource:
        case GpuCommand::contextDetachResource:
            if (request.size() == sizeof(GpuContextResource))
                result = contextResource(fromBytes<GpuContextResource>(request), command);
            break;
        case GpuCommand::resourceCreate2d:
            if (request.size() == sizeof(GpuResourceCreate2d) &&
                rendererResource(fromBytes<GpuResourceCreate2d>(request).resourceId)) {
                result = GpuResponse::errorInvalidResource;
                break;
            }
            return scanout_->processQueue(index, requestId, request, capacity);
        case GpuCommand::resourceCreate3d:
            if (request.size() == sizeof(GpuResourceCreate3d))
                result = createResource(fromBytes<GpuResourceCreate3d>(request));
            break;
        case GpuCommand::resourceAttachBacking:
            if (request.size() >= sizeof(GpuAttachBacking)) {
                const auto attach = fromBytes<GpuAttachBacking>(request);
                if (!resources_.contains(attach.resourceId))
                    return scanout_->processQueue(index, requestId, request, capacity);
                result = attachBacking(attach, request.subspan(sizeof(attach)));
            }
            break;
        case GpuCommand::resourceDetachBacking:
        case GpuCommand::resourceUnref:
            if (request.size() == sizeof(GpuResourceReference)) {
                const auto resource = fromBytes<GpuResourceReference>(request).resourceId;
#ifdef UML_OHOS_VIRTIO_VENUS
                if (command == GpuCommand::resourceUnref && blobs_.contains(resource)) {
                    result = unrefBlob(resource, requestId);
                    break;
                }
#endif
                const auto entry = resources_.find(resource);
                if (entry == resources_.end())
                    return scanout_->processQueue(index, requestId, request, capacity);
                if (command == GpuCommand::resourceUnref) {
                    if (virglScanoutResource_ == resource)
                        clearVirglScanout();
                    if (!entry->second.linear)
                        virgl_renderer_resource_unref(resource);
                    resources_.erase(entry);
                } else {
                    if (!entry->second.linear)
                        virgl_renderer_resource_detach_iov(resource, nullptr, nullptr);
                    entry->second.backing.clear();
                }
                result = GpuResponse::okNoData;
            }
            break;
        case GpuCommand::setScanout: {
            if (request.size() != sizeof(GpuSetScanout))
                break;
            const auto scanout = fromBytes<GpuSetScanout>(request);
            if (resources_.contains(scanout.resourceId)) {
                result = selectVirglScanout(scanout);
                break;
            }
            auto response = scanout_->processQueue(index, requestId, request, capacity);
            if (response.response.size() >= sizeof(header) &&
                fromBytes<GpuControlHeader>(response.response).type == static_cast<std::uint32_t>(GpuResponse::okNoData)) {
                clearVirglScanout();
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
                clearNativeScanout();
#endif
            }
            return response;
        }
        case GpuCommand::resourceFlush:
            if (request.size() == sizeof(GpuResourceFlush)) {
                const auto flush = fromBytes<GpuResourceFlush>(request);
                uml::platform::UniqueDescriptor completed;
                auto *sourceRead = fenced ? &completed : nullptr;
                if (resources_.contains(flush.resourceId)) {
                    result = flushVirglScanout(flush, sourceRead);
#ifdef UML_OHOS_VIRTIO_VENUS
                } else if (blobs_.contains(flush.resourceId)) {
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
                    if (nativeImage(flush.resourceId))
                        result = flushNativeImage(flush, sourceRead);
                    else
#endif
                    // A Virgl blob presents like a 3D resource; a flush of one
                    // that is not the scanout is a no-op, as for 3D.
                    result = flushVirglScanout(flush, sourceRead);
#endif
                } else {
                    if (unknownFlushReports_++ < 64)
                        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                            "flush_unknown id=%{public}u", flush.resourceId);
                    return scanout_->processQueue(index, requestId, request, capacity);
                }
                return finishScanout(requestId, header, result, completed);
            }
            break;
#ifdef UML_OHOS_VIRTIO_VENUS
        case GpuCommand::setScanoutBlob:
            if (request.size() == sizeof(GpuSetScanoutBlob))
                result = selectBlobScanout(fromBytes<GpuSetScanoutBlob>(request));
            break;
        case GpuCommand::resourceCreateBlob:
            if (request.size() >= sizeof(GpuResourceCreateBlob)) {
                const auto args = fromBytes<GpuResourceCreateBlob>(request);
                result = createBlob(args, request.subspan(sizeof(args)));
                if (result != GpuResponse::okNoData) {
                    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                        "blob_create_failed context=%{public}u resource=%{public}u blob=%{public}llu "
                        "memory=%{public}u flags=%{public}u size=%{public}llu response=0x%{public}x",
                        args.header.contextId, args.resourceId, static_cast<unsigned long long>(args.blobId),
                        args.memory, args.flags, static_cast<unsigned long long>(args.size),
                        static_cast<unsigned>(result));
                }
            }
            break;
        case GpuCommand::resourceMapBlob:
            if (request.size() == sizeof(GpuResourceMapBlob) && capacity >= sizeof(GpuMapInfo)) {
                const auto args = fromBytes<GpuResourceMapBlob>(request);
                std::uint32_t mapInfo = 0;
                result = mapBlob(args, requestId, mapInfo);
                if (result == GpuResponse::okNoData) {
                    return {VhostUserQueueAction::complete, toBytes(GpuMapInfo{
                        replyHeader(header, GpuResponse::okMapInfo), mapInfo, 0})};
                }
            }
            break;
        case GpuCommand::resourceUnmapBlob:
            if (request.size() == sizeof(GpuResourceUnmapBlob)) {
                const auto args = fromBytes<GpuResourceUnmapBlob>(request);
                result = unmapBlob(args.resourceId, requestId, false);
            }
            break;
#endif
        case GpuCommand::transferToHost3d:
        case GpuCommand::transferFromHost3d:
            if (request.size() == sizeof(GpuTransferHost3d))
                result = transfer(fromBytes<GpuTransferHost3d>(request), command);
            break;
        case GpuCommand::submit3d:
            if (request.size() >= sizeof(GpuSubmit3d))
                result = submit(header, request.subspan(sizeof(GpuSubmit3d)), fromBytes<GpuSubmit3d>(request).size);
            break;
        default:
            return scanout_->processQueue(index, requestId, request, capacity);
        }
        const auto reply = replyHeader(header, result);
        if (result == GpuResponse::okNoData && fenced) {
            const auto context = contexts_.contains(header.contextId) ? header.contextId : 0;
            const auto ring = (header.flags & gpuFlagInfoRingIndex) ? header.ringIndex : 0;
            const auto cookie = fences_.add(requestId, reply, context, ring, GpuFences::Clock::now());
            const int status = context ? virgl_renderer_context_create_fence(context, 0, ring, cookie)
                                       : virgl_renderer_create_fence(static_cast<int>(cookie), 0);
            if (status) {
                if (fenceSubmitReports_++ < 16)
                    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                        "renderer_fence_failed command=0x%{public}x context=%{public}u ring=%{public}u flags=0x%{public}x status=%{public}d",
                        header.type, context, static_cast<unsigned>(ring), header.flags, status);
                fences_.fail(cookie);
            }
            return {VhostUserQueueAction::defer, {}};
        }
        return {VhostUserQueueAction::complete, toBytes(reply)};
    }

private:
    struct Resource {
        bool scanout;
        bool linear;
        std::vector<iovec> backing;
    };

    void clearVirglScanout() noexcept
    {
        virglScanoutResource_ = 0;
        virglScanout_.discard();
    }

    GpuResponse selectVirglScanout(const GpuSetScanout &command)
    {
        if (command.scanoutId != primaryScanoutId)
            return GpuResponse::errorInvalidScanout;
        virgl_renderer_resource_info source{};
        if (!resources_.at(command.resourceId).scanout ||
            virgl_renderer_resource_get_info(command.resourceId, &source) || !source.tex_id ||
            !fits(command.rectangle, source.width, source.height) ||
            !validScanoutExtent(command.rectangle.width, command.rectangle.height, NativeFramePresented))
            return GpuResponse::errorInvalidParameter;
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        clearNativeScanout();
#endif
        scanout_->disableScanout();
        virglScanoutResource_ = command.resourceId;
        virglScanoutArea_ = command.rectangle;
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl",
            "scanout_select virgl resource=%{public}u tex=%{public}u size=%{public}ux%{public}u",
            command.resourceId, source.tex_id, command.rectangle.width, command.rectangle.height);
        return GpuResponse::okNoData;
    }

    GpuResponse flushVirglScanout(const GpuResourceFlush &command, uml::platform::UniqueDescriptor *completed)
    {
        const auto surface = scanout_->surfaceId();
        if (virglScanoutResource_ != command.resourceId)
            return GpuResponse::okNoData;
        virgl_renderer_resource_info source{};
        if (virgl_renderer_resource_get_info(command.resourceId, &source) || !source.tex_id)
            return GpuResponse::errorInvalidResource;
        if (!fits(command.rectangle, source.width, source.height))
            return GpuResponse::errorInvalidParameter;
        virglScanout_.setRotation(scanout_->displayRotation());
        const auto result = virglScanout_.present(display_, egl_.root, surface, source,
            virglScanoutArea_, completed);
        const bool presented = result == VirglScanout::Result::Presented;
        // A failure is always logged; a presented flush is one line per frame
        // otherwise, which is more than the product wants in its log.
        static unsigned flushReports = 0;
        if (result == VirglScanout::Result::Failed || flushReports < 4 || (flushReports & 511) == 0)
            OH_LOG_Print(LOG_APP, result == VirglScanout::Result::Failed ? LOG_ERROR : LOG_INFO, 0, "UMLVirglScanout",
                "virgl_flush resource=%{public}u format=%{public}u top=%{public}d presented=%{public}d source_fence=%{public}d reports=%{public}u",
                command.resourceId, source.virgl_format, !!(source.flags & VIRGL_RESOURCE_Y_0_TOP),
                presented, completed && completed->get() >= 0, flushReports);
        ++flushReports;
        if (result == VirglScanout::Result::Failed)
            return GpuResponse::errorUnspecified;
        if (presented)
            scanout_->notifyNativeFrame(virglScanoutArea_.width, virglScanoutArea_.height);
        return GpuResponse::okNoData;
    }

#ifdef UML_OHOS_VIRTIO_VENUS
    /* Like Kernarium, a blob is a scanout candidate whichever renderer owns
     * it: r28's gralloc allocates the display buffers as HOST3D blobs on its
     * Virgl context, and the blob's storage is the pipe resource behind the
     * kernel handle. The flush then presents it like a 3D resource. */
    GpuResponse selectBlobScanout(const GpuSetScanoutBlob &command)
    {
        if (command.scanoutId != primaryScanoutId)
            return GpuResponse::errorInvalidScanout;
        if (!command.resourceId) {
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
            clearNativeScanout();
#endif
            clearVirglScanout();
            return GpuResponse::okNoData;
        }
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        if (nativeImage(command.resourceId))
            return selectNativeScanout(command);
#endif
        if (!blobs_.contains(command.resourceId))
            return GpuResponse::errorInvalidResource;
        virgl_renderer_resource_info source{};
        if (virgl_renderer_resource_get_info(command.resourceId, &source) || !source.tex_id ||
            command.padding || !fits(command.rectangle, source.width, source.height) ||
            !validScanoutExtent(command.rectangle.width, command.rectangle.height, NativeFramePresented))
            return GpuResponse::errorInvalidParameter;
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        clearNativeScanout();
#endif
        scanout_->disableScanout();
        virglScanoutResource_ = command.resourceId;
        virglScanoutArea_ = command.rectangle;
        // hwcomposer re-selects the back buffer on every flip; keep the log bounded.
        static unsigned reports = 0;
        if (reports < 4 || (reports & 511) == 0)
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl",
                "scanout_select virgl-blob resource=%{public}u tex=%{public}u size=%{public}ux%{public}u reports=%{public}u",
                command.resourceId, source.tex_id, command.rectangle.width, command.rectangle.height, reports);
        ++reports;
        return GpuResponse::okNoData;
    }
#endif

    VhostUserQueueResult finishScanout(std::uint64_t requestId, GpuControlHeader header, GpuResponse result,
        uml::platform::UniqueDescriptor &completed)
    {
        auto reply = replyHeader(header, result);
        if (completed.get() >= 0) {
            if (fences_.watchSyncFile(requestId, reply, completed))
                return {VhostUserQueueAction::defer, {}};

            // Registration failure must not let the guest reuse the image while the GPU is reading it.
            pollfd event{completed.get(), POLLIN, 0};
            int status;
            do {
                status = poll(&event, 1, -1);
            } while (status < 0 && errno == EINTR);
            if (status != 1 || event.revents != POLLIN)
                reply = replyHeader(header, GpuResponse::errorUnspecified);
        }
        return {VhostUserQueueAction::complete, toBytes(reply)};
    }

#ifdef UML_OHOS_VIRTIO_VENUS
    static int allocateCommandMemory(void *self)
    {
        return uml_ohos_ram_open(static_cast<VirglGpuProbe *>(self)->cacheDir_.c_str());
    }
#endif

    // A release device keeps WARN and above from an app, so the renderer's
    // warnings and errors keep their level instead of joining its info.
    static void logRenderer(enum virgl_log_level_flags level, const char *message, void *)
    {
        LogLevel mapped = LOG_INFO;
        if (level >= VIRGL_LOG_LEVEL_ERROR)
            mapped = LOG_ERROR;
        else if (level == VIRGL_LOG_LEVEL_WARNING)
            mapped = LOG_WARN;
        OH_LOG_Print(LOG_APP, mapped, 0, "UMLVirgl", "%{public}s", message);
    }

    // Which guest paths work follows from the host GL: a coherent buffer
    // exports only over GL_AMD_pinned_memory, and a guest that maps one
    // elsewhere fails with GL_OUT_OF_MEMORY. Named once at WARN so a release
    // device keeps the line.
    void reportHostGl()
    {
        if (egl_.root == EGL_NO_CONTEXT || uml_virgl_egl_make_current(&egl_, egl_.root))
            return;
        const auto getString = reinterpret_cast<const GLubyte *(*)(GLenum)>(eglGetProcAddress("glGetString"));
        const auto getStringi =
            reinterpret_cast<const GLubyte *(*)(GLenum, GLuint)>(eglGetProcAddress("glGetStringi"));
        const auto getIntegerv = reinterpret_cast<void (*)(GLenum, GLint *)>(eglGetProcAddress("glGetIntegerv"));
        GLint count = 0;
        bool pinned = false, storage = false;
        if (getStringi && getIntegerv) {
            getIntegerv(GL_NUM_EXTENSIONS, &count);
            for (GLint index = 0; index < count && index < 4096; ++index) {
                const auto name = reinterpret_cast<const char *>(getStringi(GL_EXTENSIONS, static_cast<GLuint>(index)));
                if (!name)
                    continue;
                pinned = pinned || std::strcmp(name, "GL_AMD_pinned_memory") == 0;
                // GLES names buffer storage GL_EXT_buffer_storage.
                storage = storage || std::strcmp(name, "GL_ARB_buffer_storage") == 0 ||
                    std::strcmp(name, "GL_EXT_buffer_storage") == 0;
            }
        }
        const auto text = [&](GLenum name) {
            const auto value = getString ? reinterpret_cast<const char *>(getString(name)) : nullptr;
            return value ? value : "unavailable";
        };
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLVirgl",
            "host_gl vendor=%{public}s renderer=%{public}s version=%{public}s "
            "pinned_memory=%{public}d buffer_storage=%{public}d",
            text(GL_VENDOR), text(GL_RENDERER), text(GL_VERSION), pinned ? 1 : 0, storage ? 1 : 0);
        uml_virgl_egl_make_current(&egl_, EGL_NO_CONTEXT);
    }

    static virgl_renderer_gl_context createContext(void *self, int,
        virgl_renderer_gl_ctx_param *params)
    {
        return uml_virgl_egl_create_context(&static_cast<VirglGpuProbe *>(self)->egl_, params);
    }

    static void destroyContext(void *self, virgl_renderer_gl_context context)
    {
        uml_virgl_egl_destroy_context(&static_cast<VirglGpuProbe *>(self)->egl_, context);
    }

    static int makeCurrent(void *self, int, virgl_renderer_gl_context context)
    {
        return uml_virgl_egl_make_current(&static_cast<VirglGpuProbe *>(self)->egl_, context);
    }

    static void globalFence(void *self, std::uint32_t id)
    {
        static_cast<VirglGpuProbe *>(self)->fences_.retire(0, 0, id);
    }

    static void contextFence(void *self, std::uint32_t context, std::uint32_t ring, std::uint64_t id)
    {
        static_cast<VirglGpuProbe *>(self)->fences_.retire(context, ring, id);
    }

    static std::vector<std::uint8_t> capset(GpuControlHeader header, GpuCommand command,
        std::span<const std::uint8_t> request, std::size_t capacity)
    {
        std::uint32_t version = 0, size = 0;
        if (command == GpuCommand::getCapsetInfo && request.size() == sizeof(GpuGetCapsetInfo) &&
            capacity >= sizeof(GpuCapsetInfo)) {
            const auto index = fromBytes<GpuGetCapsetInfo>(request).capsetIndex;
            if (index < Capsets.size()) {
                const auto id = Capsets[index];
                virgl_renderer_get_cap_set(id, &version, &size);
                return toBytes(GpuCapsetInfo{replyHeader(header, GpuResponse::okCapsetInfo), id, version, size, 0});
            }
        }
        if (command == GpuCommand::getCapset && request.size() == sizeof(GpuGetCapset)) {
            const auto args = fromBytes<GpuGetCapset>(request);
            if (std::find(Capsets.begin(), Capsets.end(), args.capsetId) == Capsets.end())
                return toBytes(replyHeader(header, GpuResponse::errorInvalidParameter));
            virgl_renderer_get_cap_set(args.capsetId, &version, &size);
            if (size && args.version <= version && capacity - sizeof(header) >= size) {
                auto reply = toBytes(replyHeader(header, GpuResponse::okCapset));
                reply.resize(sizeof(header) + size);
                virgl_renderer_fill_caps(args.capsetId, args.version, reply.data() + sizeof(header));
                return reply;
            }
        }
        return toBytes(replyHeader(header, GpuResponse::errorInvalidParameter));
    }

    GpuResponse createGuestContext(const GpuContextCreate &args)
    {
        const auto id = args.header.contextId;
        const auto capset = args.contextInit == 0 ? virgl2CapsetId : args.contextInit;
        if (!id || args.nameLength > args.debugName.size() || contexts_.contains(id) ||
            (args.contextInit && !(features() & virtioGpuFeatureContextInit)) ||
            std::find(Capsets.begin(), Capsets.end(), capset) == Capsets.end())
            return GpuResponse::errorInvalidContext;
        try {
            contexts_.emplace(id, capset);
        } catch (const std::bad_alloc &) {
            return GpuResponse::errorOutOfMemory;
        }
        if (virgl_renderer_context_create_with_flags(id, capset, args.nameLength, args.debugName.data())) {
            contexts_.erase(id);
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl", "context_create_failed id=%{public}u capset=%{public}u",
                id, capset);
            return GpuResponse::errorUnspecified;
        }
        return GpuResponse::okNoData;
    }

    bool rendererResource(std::uint32_t id) const noexcept
    {
#ifdef UML_OHOS_VIRTIO_VENUS
        if (blobs_.contains(id))
            return true;
#endif
        return resources_.contains(id);
    }

    GpuResponse contextResource(const GpuContextResource &args, GpuCommand command)
    {
        const auto context = args.header.contextId;
        const auto resource = args.resourceId;
        const bool hasContext = contexts_.contains(context);
        const bool rendered = rendererResource(resource);
        const auto entry = resources_.find(resource);
        const bool linear = entry != resources_.end() && entry->second.linear;
        if (command == GpuCommand::contextDetachResource) {
            // Unref and context destruction can precede the explicit detach.
            if (hasContext && rendered && !linear)
                virgl_renderer_ctx_detach_resource(context, resource);
            return GpuResponse::okNoData;
        }
        if (!hasContext)
            return GpuResponse::errorInvalidContext;
        if (rendered) {
            if (!linear)
                virgl_renderer_ctx_attach_resource(context, resource);
            return GpuResponse::okNoData;
        }
        // Like Kernarium, accept the Linux KMS dumb buffer's bookkeeping
        // association. Its contents and ownership stay with the 2D device.
        return scanout_->hasResource(resource)
            ? GpuResponse::okNoData : GpuResponse::errorInvalidResource;
    }

    GpuResponse createResource(const GpuResourceCreate3d &args)
    {
        if (!args.resourceId || rendererResource(args.resourceId) || scanout_->hasResource(args.resourceId))
            return GpuResponse::errorInvalidResource;
        const bool linear = args.target != TargetBuffer &&
            (args.width > MaxRendererDimension || args.height > MaxRendererDimension ||
             args.depth > MaxRendererDimension);
        virgl_renderer_resource_create_args resource {
            args.resourceId, args.target, args.format, args.bind, args.width, args.height,
            args.depth, args.arraySize, args.lastLevel, args.sampleCount, args.flags
        };
        try {
            resources_.try_emplace(args.resourceId,
                Resource{!linear && scanoutTexture(args), linear, {}});
        } catch (const std::bad_alloc &) {
            return GpuResponse::errorOutOfMemory;
        }
        if (linear) {
            // The buffer's bytes are the guest's own pages, attached below;
            // a renderer texture of this shape would be refused.
            return GpuResponse::okNoData;
        }
        const int result = virgl_renderer_resource_create(&resource, nullptr, 0);
        if (result) {
            resources_.erase(args.resourceId);
            return result == -ENOMEM ? GpuResponse::errorOutOfMemory : GpuResponse::errorUnspecified;
        }
        const auto count = resources_.size();
        if (count > peakResourceCount_) {
            peakResourceCount_ = count;
            if (count >= 512 && (count & (count - 1)) == 0)
                OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl", "resource_high_watermark=%{public}zu", count);
        }
        return GpuResponse::okNoData;
    }

#ifdef UML_OHOS_VIRTIO_VENUS
    struct Blob {
        std::uint64_t size = 0;
        std::uint32_t flags = 0;
        std::optional<std::uint64_t> offset;
        std::unique_ptr<GpuBufferBacking> backing;
    };

#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
    static int exportNativeImage(void *self, void *allocation, std::uint32_t resource, std::uint64_t size)
    {
        auto &gpu = *static_cast<VirglGpuProbe *>(self);
        const auto &lease = *static_cast<const NativeImageLease *>(allocation);
        if (size != lease->size)
            return -1;
        uml::platform::UniqueDescriptor fd(exportNativeBuffer(lease->native.get(), size));
        if (fd.get() < 0)
            return -1;
        std::lock_guard lock(gpu.nativeImageMutex_);
        if (gpu.nativeExportResource_ != resource)
            return -1;
        try {
            if (!gpu.nativeImages_.emplace(resource, lease).second)
                return -1;
        } catch (const std::bad_alloc &) {
            return -1;
        }
        return fd.release();
    }

    NativeImageLease nativeImage(std::uint32_t resource)
    {
        std::lock_guard lock(nativeImageMutex_);
        const auto entry = nativeImages_.find(resource);
        return entry != nativeImages_.end() ? entry->second : NativeImageLease{};
    }

    static int exportPrimeBuffer(void *self, void *device, std::uint64_t memory, std::uint32_t resource,
        std::uint64_t size)
    {
        auto &gpu = *static_cast<VirglGpuProbe *>(self);
        auto buffer = getNativeMemory(device, memory);
        uml::platform::UniqueDescriptor fd(exportNativeBuffer(buffer.get(), size));
        if (fd.get() < 0)
            return -1;
        std::lock_guard lock(gpu.nativeImageMutex_);
        if (gpu.nativeExportResource_ != resource)
            return -1;
        try {
            if (!gpu.nativeBuffers_.emplace(resource, std::move(buffer)).second)
                return -1;
        } catch (const std::bad_alloc &) {
            return -1;
        }
        return fd.release();
    }

    static bool acquireNativeImage(void *self, void *device, std::uint32_t resource, std::uint32_t format,
        std::uint32_t width, std::uint32_t height, virgl_renderer_image_memory *result)
    {
        auto image = static_cast<VirglGpuProbe *>(self)->nativeImage(resource);
        if (!image || (format != VK_FORMAT_UNDEFINED &&
            (image->format != format || image->width != width || image->height != height)))
            return false;
        VkNativeBufferPropertiesOHOS properties{};
        if (!queryNativeImage(device, image->native.get(), image->format, properties) ||
            properties.allocationSize != image->size)
            return false;
        return retainNativeImage(std::move(image), properties.memoryTypeBits, result);
    }

    static bool acquireNativeEglImage(void *self, const virgl_renderer_gl_image_info *request,
        virgl_renderer_gl_image *result)
    {
        auto &gpu = *static_cast<VirglGpuProbe *>(self);
        auto image = gpu.nativeImage(request->resource_id);

        const bool bgra = request->format == VIRGL_FORMAT_B8G8R8A8_UNORM ||
            request->format == VIRGL_FORMAT_B8G8R8X8_UNORM;
        const bool rgba = request->format == VIRGL_FORMAT_R8G8B8A8_UNORM ||
            request->format == VIRGL_FORMAT_R8G8B8X8_UNORM;
        const auto format = bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        if (!bgra && !rgba)
            return false;
        std::unique_ptr<VulkanBlobScanout::PrimeTexture> texture;
        if (image) {
            if (image->format != format || request->offset || request->stride != image->pitch ||
                request->width != image->width || request->height != image->height)
                return false;
        } else {
            std::lock_guard lock(gpu.nativeImageMutex_);
            const auto buffer = gpu.nativeBuffers_.find(request->resource_id);
            const auto blob = gpu.blobs_.find(request->resource_id);
            if (buffer == gpu.nativeBuffers_.end() || blob == gpu.blobs_.end())
                return false;
            texture = gpu.nativeScanout_.createPrimeTexture(buffer->second.get(),
                {request->width, request->height}, {blob->second.size, request->stride, request->offset}, bgra);
            if (!texture)
                return false;
        }

        const auto create = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
        const auto destroy = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        auto window = wrapNativeMemory(image ? image->native.get() : texture->image());
        if (!create || !destroy || !window)
            return false;
        std::unique_ptr<NativeEglImage> imported(new (std::nothrow) NativeEglImage{
            gpu.display_, destroy, std::move(image), std::move(window), std::move(texture)});
        if (!imported)
            return false;
        const EGLint attributes[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        imported->image = create(gpu.display_, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_OHOS,
            static_cast<EGLClientBuffer>(imported->window.get()), attributes);
        if (imported->image == EGL_NO_IMAGE_KHR) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl", "native_egl_image error=0x%{public}x", eglGetError());
            return false;
        }
        const bool copied = imported->texture != nullptr;
        *result = {imported->image, imported.release(), [](void *lease) { delete static_cast<NativeEglImage *>(lease); },
            copied ? +[](void *lease) { return static_cast<NativeEglImage *>(lease)->refresh(); } : nullptr,
            copied ? +[](void *lease) { static_cast<NativeEglImage *>(lease)->finishRead(); } : nullptr};
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl",
            "native_egl_import resource=%{public}u format=%{public}u stride=%{public}u copied=%{public}d",
            request->resource_id, request->format, request->stride, copied);
        return true;
    }

    void clearNativeScanout() noexcept
    {
        nativeScanoutResource_ = 0;
        nativeScanout_.discard();
    }

    GpuResponse selectNativeScanout(const GpuSetScanoutBlob &command)
    {
        if (command.scanoutId != primaryScanoutId)
            return GpuResponse::errorInvalidScanout;
        if (!command.resourceId) {
            clearNativeScanout();
            return GpuResponse::okNoData;
        }
        const auto lease = nativeImage(command.resourceId);
        if (!lease)
            return GpuResponse::errorInvalidResource;
        const auto &image = *lease;
        const auto &area = command.rectangle;
        if (command.padding || command.width != image.width || command.height != image.height ||
            !validScanoutExtent(area.width, area.height, NativeFramePresented) ||
            image.format != VK_FORMAT_B8G8R8A8_UNORM ||
            command.format != static_cast<std::uint32_t>(GpuFormat::b8g8r8a8Unorm) ||
            area.x || area.y || area.width != image.width || area.height != image.height ||
            command.strides != std::array<std::uint32_t, 4>{image.pitch} ||
            command.offsets != std::array<std::uint32_t, 4>{})
            return GpuResponse::errorInvalidParameter;
        nativeScanoutResource_ = command.resourceId;
        clearVirglScanout();
        scanout_->disableScanout();
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl",
            "scanout_select native resource=%{public}u size=%{public}ux%{public}u",
            command.resourceId, command.width, command.height);
        return GpuResponse::okNoData;
    }

    GpuResponse flushNativeImage(const GpuResourceFlush &command, uml::platform::UniqueDescriptor *completed)
    {
        const auto lease = nativeImage(command.resourceId);
        if (!lease)
            return GpuResponse::errorInvalidResource;
        const auto &image = *lease;
        const auto &area = command.rectangle;
        if (!fits(area, image.width, image.height))
            return GpuResponse::errorInvalidParameter;
        if (nativeScanoutResource_ != command.resourceId)
            return GpuResponse::okNoData;
        const auto result = nativeScanout_.present(scanout_->surfaceId(), image.native.get(),
            image.width, image.height, completed);
        OH_LOG_Print(LOG_APP, result.error ? LOG_ERROR : LOG_INFO, 0, "UMLBlobScanout",
            "venus_flush resource=%{public}u result=%{public}d source_fence=%{public}d displayed=%{public}d",
            nativeScanoutResource_, result.error, completed && completed->get() >= 0, result.displayed);
        if (result.error)
            return GpuResponse::errorUnspecified;
        if (result.displayed)
            scanout_->notifyNativeFrame(image.width, image.height);
        return GpuResponse::okNoData;
    }
#endif

    struct PendingMap {
        std::uint64_t request;
        std::uint64_t offset;
        std::uint32_t resource;
        bool map;
        bool retire;
    };

    GpuResponse createBlob(const GpuResourceCreateBlob &args, std::span<const std::uint8_t> entries)
    {
        // Like Kernarium, any 3D context may create a host-visible blob:
        // Venus publishes Vulkan device memory and Virgl the coherent buffer
        // storage behind GL_ARB_buffer_storage. The Android guest's gralloc
        // allocates every display buffer as a Virgl blob on its Virgl context.
        if (!contexts_.contains(args.header.contextId)) {
            std::string live;
            for (const auto &[liveId, liveCapset] : contexts_) {
                live += std::to_string(liveId) + ":" + std::to_string(liveCapset) + " ";
            }
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                "blob_context_invalid context=%{public}u live=[%{public}s]",
                args.header.contextId, live.c_str());
            return GpuResponse::errorInvalidContext;
        }
        if (!args.resourceId || rendererResource(args.resourceId) || scanout_->hasResource(args.resourceId))
            return GpuResponse::errorInvalidResource;
        if (args.memory != blobMemoryHost3d || (args.flags & ~blobFlagMask) || !entries.empty() ||
            args.entryCount || !args.size ||
            ((args.flags & blobFlagMappable) &&
             (args.size % hostVisibleSharedMemoryAlignment || args.size > hostVisibleSharedMemoryRegionSize)))
            return GpuResponse::errorInvalidParameter;
        if (blobs_.size() >= MaxBlobResources)
            return GpuResponse::errorOutOfMemory;

        const virgl_renderer_resource_create_blob_args create{
            args.resourceId, args.header.contextId, args.memory, args.flags, args.blobId, args.size, nullptr, 0
        };
        try {
            auto &blob = blobs_.try_emplace(args.resourceId).first->second;
            blob.size = args.size;
            blob.flags = args.flags;
        } catch (const std::bad_alloc &) {
            return GpuResponse::errorOutOfMemory;
        }
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        // get_blob runs on the render worker and returns before create_blob.
        // Publish only for the resource whose creation is in flight.
        {
            std::lock_guard lock(nativeImageMutex_);
            nativeExportResource_ = args.resourceId;
        }
#endif
        const auto result = virgl_renderer_resource_create_blob(&create);
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        {
            std::lock_guard lock(nativeImageMutex_);
            nativeExportResource_ = 0;
            if (result) {
                nativeImages_.erase(args.resourceId);
                nativeBuffers_.erase(args.resourceId);
            }
        }
#endif
        if (result) {
            blobs_.erase(args.resourceId);
            return GpuResponse::errorUnspecified;
        }
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        if (const auto image = nativeImage(args.resourceId)) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirgl",
                "native_image_blob resource=%{public}u format=%{public}u stride=%{public}u size=%{public}llu",
                args.resourceId, image->format, image->pitch, static_cast<unsigned long long>(image->size));
        }
#endif
        return GpuResponse::okNoData;
    }

    GpuResponse mapBlob(const GpuResourceMapBlob &args, std::uint64_t request, std::uint32_t &mapInfo)
    {
        const auto entry = blobs_.find(args.resourceId);
        if (entry == blobs_.end())
            return GpuResponse::errorInvalidResource;
        auto &blob = entry->second;
        if (blob.offset || !(blob.flags & blobFlagMappable) || args.padding ||
            args.offset % hostVisibleSharedMemoryAlignment || args.offset >= hostVisibleSharedMemoryRegionSize ||
            blob.size > hostVisibleSharedMemoryRegionSize - args.offset ||
            std::any_of(blobs_.begin(), blobs_.end(), [&](const auto &resource) {
                const auto &other = resource.second;
                return other.offset && args.offset < *other.offset + other.size &&
                    *other.offset < args.offset + blob.size;
            }))
            return GpuResponse::errorInvalidParameter;
        const auto mapFailure = [&](const char *stage, int detail) {
            if (blobMapFailureReports_++ < 8)
                OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                    "blob_map_failed stage=%{public}s resource=%{public}u flags=%{public}u size=%{public}llu detail=%{public}d",
                    stage, args.resourceId, blob.flags, static_cast<unsigned long long>(blob.size), detail);
            return GpuResponse::errorUnspecified;
        };
        if (virgl_renderer_resource_get_map_info(args.resourceId, &mapInfo))
            return mapFailure("map_info", 0);
        if (mapInfo == mapCacheNone)
            return mapFailure("map_info_none", 0);

        auto handle = exportBlobMapping(args.resourceId, blob);
        if (handle.get() < 0)
            return mapFailure("export", 0);
        VhostUserSharedMemoryAction action{};
        action.type = VhostUserSharedMemoryAction::Type::map;
        action.actionId = request;
        action.regionId = hostVisibleSharedMemoryRegionId;
        action.regionOffset = args.offset;
        action.length = blob.size;
        action.writable = true;
        action.descriptor = std::move(handle);
        memoryAction_ = std::move(action);
        pendingMap_ = PendingMap{request, args.offset, args.resourceId, true, false};
        return GpuResponse::okNoData;
    }

    uml::platform::UniqueDescriptor exportBlobMapping(std::uint32_t id, Blob &blob)
    {
        if (blob.backing)
            return blob.backing->exportHandle();

        int fd = -1;
        std::uint32_t type = 0;
        if (virgl_renderer_resource_export_blob(id, &type, &fd))
            return {};
        uml::platform::UniqueDescriptor exported(fd);
        struct stat stat{};
        if (type == VIRGL_RENDERER_BLOB_FD_TYPE_SHM && fstat(fd, &stat) == 0 && S_ISREG(stat.st_mode) &&
            stat.st_size > 0 && blob.size <= static_cast<std::uint64_t>(stat.st_size))
            return exported;

        if (type != VIRGL_RENDERER_BLOB_FD_TYPE_NATIVE_BUFFER &&
            type != VIRGL_RENDERER_BLOB_FD_TYPE_OPAQUE && type != VIRGL_RENDERER_BLOB_FD_TYPE_DMABUF)
            return {};

        // The renderer validated the length against its device allocation.
        // Its export FD still has to support direct shared CPU mappings.
        try {
            blob.backing = GpuBufferBacking::import(cacheDir_.c_str(), fd, blob.size);
        } catch (const std::bad_alloc &) {
            return {};
        }
        return blob.backing ? blob.backing->exportHandle() : uml::platform::UniqueDescriptor{};
    }

    GpuResponse unmapBlob(std::uint32_t id, std::uint64_t request, bool retire)
    {
        const auto entry = blobs_.find(id);
        if (entry == blobs_.end())
            return GpuResponse::errorInvalidResource;
        const auto &blob = entry->second;
        if (!blob.offset)
            return GpuResponse::errorInvalidParameter;
        VhostUserSharedMemoryAction action{};
        action.type = VhostUserSharedMemoryAction::Type::unmap;
        action.actionId = request;
        action.regionId = hostVisibleSharedMemoryRegionId;
        action.regionOffset = *blob.offset;
        action.length = blob.size;
        memoryAction_ = std::move(action);
        pendingMap_ = PendingMap{request, *blob.offset, id, false, retire};
        return GpuResponse::okNoData;
    }

    GpuResponse unrefBlob(std::uint32_t id, std::uint64_t request)
    {
        if (blobs_.at(id).offset)
            return unmapBlob(id, request, true);
        releaseBlob(id);
        return GpuResponse::okNoData;
    }

    void releaseBlob(std::uint32_t id)
    {
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        if (nativeScanoutResource_ == id)
            clearNativeScanout();
#endif
        if (virglScanoutResource_ == id)
            clearVirglScanout();
        virgl_renderer_resource_unref(id);
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
        {
            std::lock_guard lock(nativeImageMutex_);
            nativeImages_.erase(id);
            nativeBuffers_.erase(id);
        }
#endif
        blobs_.erase(id);
    }
#endif

    GpuResponse attachBacking(const GpuAttachBacking &args, std::span<const std::uint8_t> entries)
    {
        auto &resource = resources_.at(args.resourceId);
        auto &backing = resource.backing;
        if (!mapper_ || !backing.empty() || !args.entryCount || args.entryCount > MaxBackingEntries ||
            entries.size() != args.entryCount * sizeof(GpuMemoryEntry))
            return GpuResponse::errorInvalidParameter;
        std::vector<iovec> mapped;
        mapped.reserve(args.entryCount);
        for (std::uint32_t index = 0; index < args.entryCount; ++index) {
            const auto entry = fromBytes<GpuMemoryEntry>(entries.subspan(index * sizeof(GpuMemoryEntry)));
            auto memory = mapper_(entry.address, entry.length);
            if (!entry.length || memory.size() != entry.length)
                return GpuResponse::errorInvalidParameter;
            mapped.push_back({memory.data(), memory.size()});
        }
        if (!resource.linear && virgl_renderer_resource_attach_iov(args.resourceId, mapped.data(), mapped.size()))
            return GpuResponse::errorUnspecified;
        backing = std::move(mapped);
        return GpuResponse::okNoData;
    }

    GpuResponse transfer(const GpuTransferHost3d &args, GpuCommand command)
    {
        const auto entry = resources_.find(args.resourceId);
        if (entry == resources_.end()) {
            if (unknownTransferReports_++ < 64)
                OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                    "transfer_unknown id=%{public}u context=%{public}u level=%{public}u "
                    "box=%{public}ux%{public}u",
                    args.resourceId, args.header.contextId, args.level, args.box.width,
                    args.box.height);
            return GpuResponse::errorInvalidResource;
        }
        // A linear resource's bytes are the guest's pages; there is no
        // renderer copy to move into or out of.
        if (entry->second.linear)
            return GpuResponse::okNoData;
        virgl_box box {args.box.x, args.box.y, args.box.z, args.box.width, args.box.height, args.box.depth};
        const int result = command == GpuCommand::transferToHost3d
            ? virgl_renderer_transfer_write_iov(args.resourceId, args.header.contextId, args.level,
                args.stride, args.layerStride, &box, args.offset, nullptr, 0)
            : virgl_renderer_transfer_read_iov(args.resourceId, args.header.contextId, args.level,
                args.stride, args.layerStride, &box, args.offset, nullptr, 0);
        return result ? GpuResponse::errorUnspecified : GpuResponse::okNoData;
    }

    GpuResponse submit(const GpuControlHeader &header, std::span<const std::uint8_t> data, std::size_t size)
    {
        const auto context = contexts_.find(header.contextId);
        if (context == contexts_.end())
            return GpuResponse::errorInvalidContext;
        if (data.size() != size || size > MaxCommandBytes || size % sizeof(std::uint32_t) ||
            (!size && !(header.flags & gpuFlagFence)))
            return GpuResponse::errorInvalidParameter;
        std::vector<std::uint32_t> words(size / sizeof(std::uint32_t));
        // Mesa can submit a fence on its own to export a sync file.
        if (size)
            std::memcpy(words.data(), data.data(), size);
        const int result = virgl_renderer_submit_cmd(words.data(), header.contextId, words.size());
        if (result && commandFailureReports_++ < 16)
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl",
                "renderer_submit_failed context=%{public}u capset=%{public}u bytes=%{public}zu flags=0x%{public}x first=0x%{public}x status=%{public}d",
                header.contextId, context->second, size, header.flags, words.empty() ? 0 : words.front(), result);
        if (!result && rendererHasWork())
            fences_.trackRendererWork(GpuFences::Clock::now());
        return result ? GpuResponse::errorUnspecified : GpuResponse::okNoData;
    }

    static bool rendererHasWork()
    {
#ifdef UML_OHOS_VIRTIO_VENUS
        return virgl_renderer_has_pending_work();
#else
        return false;
#endif
    }

    void pollRenderer(GpuFences::Clock::time_point now, bool timerTick)
    {
        const auto before = fences_.pendingRenderer();
        virgl_renderer_poll();
        const auto expired = fences_.expire(now);
        if (expired && fenceTimeoutReports_++ < 16)
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirgl", "renderer_fence_expired=%{public}zu", expired);
        fences_.finishPoll(now, timerTick, before != fences_.pendingRenderer(), rendererHasWork());
    }

    std::unique_ptr<VirtioGpu2d> scanout_;
    GpuFences fences_;
    unsigned fenceTimeoutReports_ = 0;
    unsigned fenceSubmitReports_ = 0;
    unsigned commandFailureReports_ = 0;
    unsigned unknownTransferReports_ = 0;
    unsigned unknownFlushReports_ = 0;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    uml_virgl_egl egl_ {};
    virgl_renderer_callbacks callbacks_ {};
    GuestMapper mapper_;
    std::map<std::uint32_t, std::uint32_t> contexts_;
    unsigned blobMapFailureReports_ = 0;
#ifdef UML_OHOS_VIRTIO_VENUS
    std::string cacheDir_;
    virgl_renderer_native_memory nativeMemory_ = NativeMemoryExport;
#ifdef UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE
    std::mutex nativeImageMutex_;
    std::uint32_t nativeExportResource_ = 0;
    std::map<std::uint32_t, NativeImageLease> nativeImages_;
    std::map<std::uint32_t, NativeBufferRef> nativeBuffers_;
    VulkanBlobScanout nativeScanout_;
    std::uint32_t nativeScanoutResource_ = 0;
#endif
    std::map<std::uint32_t, Blob> blobs_;
    std::optional<VhostUserSharedMemoryAction> memoryAction_;
    std::optional<PendingMap> pendingMap_;
#endif
    std::map<std::uint32_t, Resource> resources_;
    std::size_t peakResourceCount_ = 0;
    VirglScanout virglScanout_;
    std::uint32_t virglScanoutResource_ = 0;
    GpuRectangle virglScanoutArea_{};
};

} // namespace

std::unique_ptr<VhostUserDevice> makeVirtioGpuVirgl(
    const char *cacheDir, int pixels, int notifications, ScanoutExtent extent, std::uint32_t displayDpi)
{
    return std::make_unique<VirglGpuProbe>(cacheDir, pixels, notifications, extent, displayDpi);
}

} // namespace uml::ohos
