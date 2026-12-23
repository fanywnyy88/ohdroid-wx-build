// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpu_native_buffer_probe.hpp"
#include "gpu_2d.hpp"
#include "display/native_gpu_buffer.hpp"
#include "display/vulkan_blob_scanout.hpp"
#include "display/tests/host-gpu/vulkan_native_buffer_check.h"
#include "display/tests/host-gpu/vulkan_native_buffer_protocol.h"
#include "memory/shared_backing.hpp"
#include "protocol.hpp"
#include "vhost_user_device.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <hilog/log.h>
#include <set>
#include <string>
#include <sys/mman.h>

namespace uml::ohos {
namespace {

using namespace uml::virtio;
using namespace uml::gpu::protocol;

GpuControlHeader answer(GpuControlHeader request, GpuResponse response)
{
    request.type = static_cast<std::uint32_t>(response);
    request.flags &= gpuFlagFence;
    request.fenceId = request.flags ? request.fenceId : 0;
    request.ringIndex = 0;
    request.padding = {};
    return request;
}

class NativeBufferProbeGpu final : public VhostUserDevice {
public:
    NativeBufferProbeGpu(const char *cacheDir, int pixels, int notifications)
        : display_(makeVirtioGpu2d(pixels, notifications, ScanoutDefaultWidth, ScanoutDefaultHeight)),
          cacheDir_(cacheDir)
    {
    }

    const char *name() const noexcept override { return "OHOS Virtio-GPU NativeBuffer probe"; }
    std::uint64_t features() const noexcept override
    {
        return virtioGpuFeatureVirgl | virtioGpuFeatureResourceBlob;
    }
    std::size_t queueCount() const noexcept override { return display_->queueCount(); }
    int eventDescriptor() const noexcept override { return display_->eventDescriptor(); }

    void drainEventSource() override
    {
        const auto surface = display_->surfaceId();
        display_->drainEventSource();
        if (surface != display_->surfaceId() && scanoutFlushed_) {
            if (const auto *blob = findBlob(activeScanout_))
                (void)presentScanout(*blob);
        }
    }
    std::vector<std::uint8_t> configuration() const override { return display_->configuration(); }

    void writeConfiguration(std::uint32_t offset, std::uint32_t flags,
        std::span<const std::uint8_t> value) override
    {
        display_->writeConfiguration(offset, flags, value);
    }

    void setGuestMapper(GuestMapper mapper) override { display_->setGuestMapper(std::move(mapper)); }

    std::optional<VhostUserSharedMemoryRegion> sharedMemoryRegion() const noexcept override
    {
        return VhostUserSharedMemoryRegion{hostVisibleSharedMemoryRegionId, hostVisibleSharedMemoryRegionSize};
    }

    bool takeSharedMemoryAction(VhostUserSharedMemoryAction &action) override
    {
        if (!action_)
            return false;
        action = std::move(*action_);
        action_.reset();
        return true;
    }

    void completeSharedMemoryAction(std::uint64_t id, bool success) noexcept override
    {
        if (!pending_ || pending_->requestId != id)
            return;
        const auto pending = *pending_;
        if (success)
            pending.blob->offset = pending.map ? std::optional{pending.offset} : std::nullopt;
        pending_.reset();
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UmlVulkanMemory",
            "guest_backing_%{public}s=%{public}d", pending.map ? "map" : "unmap", success);
    }

    void reset() noexcept override
    {
        contexts_.clear();
        pending_.reset();
        action_.reset();
        presenter_.reset();
        blobs_ = {};
        clearScanout();
        display_->reset();
    }

    VhostUserQueueResult processQueue(std::uint32_t index, std::uint64_t requestId,
        std::span<const std::uint8_t> request, std::size_t capacity) override
    {
        if (index != gpuControlQueue || request.size() < sizeof(GpuControlHeader))
            return display_->processQueue(index, requestId, request, capacity);
        if (capacity < sizeof(GpuControlHeader))
            return {VhostUserQueueAction::complete, {}};
        const auto header = fromBytes<GpuControlHeader>(request);
        const auto command = static_cast<GpuCommand>(header.type);
        GpuResponse response = GpuResponse::errorInvalidParameter;
        switch (command) {
        case GpuCommand::contextCreate:
            if (request.size() == sizeof(GpuContextCreate) && header.contextId) {
                try {
                    if (contexts_.insert(header.contextId).second)
                        response = GpuResponse::okNoData;
                } catch (const std::bad_alloc &) {
                    response = GpuResponse::errorOutOfMemory;
                }
            }
            break;
        case GpuCommand::contextDestroy:
            if (request.size() == sizeof(header) && contexts_.erase(header.contextId))
                response = GpuResponse::okNoData;
            break;
        case GpuCommand::contextAttachResource:
        case GpuCommand::contextDetachResource:
            if (request.size() == sizeof(GpuContextResource) && contexts_.contains(header.contextId) &&
                findBlob(fromBytes<GpuContextResource>(request).resourceId))
                response = GpuResponse::okNoData;
            break;
        case GpuCommand::resourceCreateBlob:
            if (request.size() == sizeof(GpuResourceCreateBlob))
                response = createBlob(fromBytes<GpuResourceCreateBlob>(request));
            break;
        case GpuCommand::setScanoutBlob:
            if (request.size() == sizeof(GpuSetScanoutBlob))
                response = setScanout(fromBytes<GpuSetScanoutBlob>(request));
            break;
        case GpuCommand::setScanout: {
            auto result = display_->processQueue(index, requestId, request, capacity);
            if (result.response.size() >= sizeof(header) &&
                fromBytes<GpuControlHeader>(result.response).type == static_cast<std::uint32_t>(GpuResponse::okNoData))
                clearScanout();
            return result;
        }
        case GpuCommand::resourceFlush:
            if (request.size() == sizeof(GpuResourceFlush)) {
                const auto flush = fromBytes<GpuResourceFlush>(request);
                if (!findBlob(flush.resourceId))
                    return display_->processQueue(index, requestId, request, capacity);
                response = flushScanout(flush);
            }
            break;
        case GpuCommand::resourceMapBlob:
            if (request.size() == sizeof(GpuResourceMapBlob) && capacity >= sizeof(GpuMapInfo)) {
                const auto map = fromBytes<GpuResourceMapBlob>(request);
                auto *blob = findBlob(map.resourceId);
                if (blob && !blob->offset && availableRange(map.offset, blob->buffer->backing().size()) &&
                    queueMappingAction(*blob, requestId, map.offset, true))
                    return {VhostUserQueueAction::complete, toBytes(GpuMapInfo{
                        answer(header, GpuResponse::okMapInfo), mapCacheCached, 0})};
            }
            break;
        case GpuCommand::resourceUnmapBlob:
            if (request.size() == sizeof(GpuResourceUnmapBlob)) {
                auto *blob = findBlob(fromBytes<GpuResourceUnmapBlob>(request).resourceId);
                if (blob && blob->offset && queueMappingAction(*blob, requestId, *blob->offset, false))
                    response = GpuResponse::okNoData;
            }
            break;
        case GpuCommand::resourceUnref:
            if (request.size() == sizeof(GpuResourceReference)) {
                const auto id = fromBytes<GpuResourceReference>(request).resourceId;
                auto *blob = findBlob(id);
                if (!blob)
                    return display_->processQueue(index, requestId, request, capacity);
                if (!blob->offset && (!pending_ || pending_->blob != blob)) {
                    if (activeScanout_ == id)
                        clearScanout();
                    *blob = {};
                    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UmlVulkanMemory", "guest_backing_release=%{public}u", id);
                    response = GpuResponse::okNoData;
                }
            }
            break;
        case GpuCommand::submit3d:
            if (contexts_.contains(header.contextId) &&
                request.size() == sizeof(GpuSubmit3d) + 2 * sizeof(std::uint32_t) &&
                fromBytes<GpuSubmit3d>(request).size == 2 * sizeof(std::uint32_t) &&
                fromBytes<std::uint32_t>(request.subspan(sizeof(GpuSubmit3d))) == UML_NATIVE_BUFFER_EXCHANGE) {
                const auto selector = fromBytes<std::uint32_t>(request.last(sizeof(std::uint32_t)));
                if (selector && selector <= UML_NATIVE_BUFFER_BLOB_COUNT && blobs_[selector - 1].offset)
                    response = exchange(blobs_[selector - 1]);
            }
            break;
        default:
            return display_->processQueue(index, requestId, request, capacity);
        }
        return {VhostUserQueueAction::complete, toBytes(answer(header, response))};
    }

private:
    struct Blob {
        std::uint32_t resource = 0;
        bool scanout = false;
        std::unique_ptr<NativeGpuBuffer> buffer;
        std::optional<std::uint64_t> offset;
    };

    struct Pending {
        Blob *blob;
        std::uint64_t offset;
        std::uint64_t requestId;
        bool map;
    };

    Blob *findBlob(std::uint32_t id)
    {
        if (!id)
            return nullptr;
        const auto entry = std::find_if(blobs_.begin(), blobs_.end(),
            [id](const Blob &blob) { return blob.resource == id; });
        return entry == blobs_.end() ? nullptr : &*entry;
    }

    GpuResponse createBlob(const GpuResourceCreateBlob &create)
    {
        if (!create.resourceId || findBlob(create.resourceId) || !create.blobId ||
            create.blobId > blobs_.size() || create.memory != blobMemoryHost3d ||
            create.flags != blobFlagMappable || create.entryCount)
            return GpuResponse::errorInvalidParameter;

        const bool scanout = create.blobId > UML_NATIVE_BUFFER_BLOB_COUNT;
        if (create.size != (scanout ? UML_NATIVE_BUFFER_SCANOUT_SIZE : UML_NATIVE_BUFFER_SIZE))
            return GpuResponse::errorInvalidParameter;

        auto &blob = blobs_[create.blobId - 1];
        if (blob.buffer)
            return GpuResponse::errorInvalidResource;
        const OH_NativeBuffer_Config config {
            .width = scanout ? UML_NATIVE_BUFFER_SCANOUT_WIDTH : 64,
            .height = scanout ? UML_NATIVE_BUFFER_SCANOUT_HEIGHT : 64,
            .format = scanout ? NATIVEBUFFER_PIXEL_FMT_BGRA_8888 : NATIVEBUFFER_PIXEL_FMT_RGBA_8888,
            .usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_CPU_WRITE |
                NATIVEBUFFER_USAGE_HW_TEXTURE | NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_MEM_DMA,
            .stride = 0};
        try {
            blob.buffer = NativeGpuBuffer::allocate(cacheDir_.c_str(), config, create.size);
        } catch (const std::bad_alloc &) {
            return GpuResponse::errorOutOfMemory;
        }
        if (!blob.buffer)
            return GpuResponse::errorUnspecified;
        blob.resource = create.resourceId;
        blob.scanout = scanout;
        return GpuResponse::okNoData;
    }

    void clearScanout() noexcept
    {
        activeScanout_ = 0;
        scanoutFlushed_ = false;
    }

    GpuResponse setScanout(const GpuSetScanoutBlob &command)
    {
        if (command.scanoutId != primaryScanoutId)
            return GpuResponse::errorInvalidScanout;
        if (!command.resourceId) {
            clearScanout();
            return GpuResponse::okNoData;
        }
        const auto *blob = findBlob(command.resourceId);
        if (!blob || !blob->scanout)
            return GpuResponse::errorInvalidResource;
        OH_NativeBuffer_Config config{};
        OH_NativeBuffer_GetConfig(blob->buffer->native(), &config);
        const auto &area = command.rectangle;
        if (command.padding || command.width != static_cast<std::uint32_t>(config.width) ||
            command.height != static_cast<std::uint32_t>(config.height) ||
            command.format != static_cast<std::uint32_t>(GpuFormat::b8g8r8a8Unorm) ||
            area.x || area.y || area.width != command.width || area.height != command.height ||
            config.stride <= 0 || command.strides != std::array<std::uint32_t, 4>{static_cast<std::uint32_t>(config.stride)} ||
            command.offsets != std::array<std::uint32_t, 4>{})
            return GpuResponse::errorInvalidParameter;

        activeScanout_ = command.resourceId;
        scanoutFlushed_ = false;
        return GpuResponse::okNoData;
    }

    GpuResponse flushScanout(const GpuResourceFlush &command)
    {
        const auto *blob = findBlob(command.resourceId);
        if (!blob || !blob->scanout)
            return GpuResponse::errorInvalidResource;
        const auto &area = command.rectangle;
        const auto width = UML_NATIVE_BUFFER_SCANOUT_WIDTH;
        const auto height = UML_NATIVE_BUFFER_SCANOUT_HEIGHT;
        if (!area.width || !area.height || area.x >= width || area.y >= height ||
            area.width > width - area.x || area.height > height - area.y)
            return GpuResponse::errorInvalidParameter;
        if (activeScanout_ != command.resourceId)
            return GpuResponse::okNoData;

        scanoutFlushed_ = true;
        return presentScanout(*blob);
    }

    GpuResponse presentScanout(const Blob &blob)
    {
        const auto surface = display_->surfaceId();
        if (!surface)
            return GpuResponse::okNoData;
        const auto width = UML_NATIVE_BUFFER_SCANOUT_WIDTH;
        const auto height = UML_NATIVE_BUFFER_SCANOUT_HEIGHT;
        const auto result = presenter_.present(surface, blob.buffer->native(), width, height);
        const int error = result.error ? result.error : result.displayed ? 0 : EIO;
        OH_LOG_Print(LOG_APP, error ? LOG_ERROR : LOG_INFO, 0, "UMLBlobScanout",
            "blob_flush resource=%{public}u result=%{public}d", blob.resource, error);
        if (error)
            return GpuResponse::errorUnspecified;
        display_->notifyNativeFrame(width, height);
        return GpuResponse::okNoData;
    }

    bool availableRange(std::uint64_t offset, std::size_t length) const noexcept
    {
        if (offset % hostVisibleSharedMemoryAlignment || offset >= hostVisibleSharedMemoryRegionSize ||
            length > hostVisibleSharedMemoryRegionSize - offset)
            return false;
        return std::none_of(blobs_.begin(), blobs_.end(), [offset, length](const Blob &other) {
            return other.offset && offset < *other.offset + other.buffer->backing().size() &&
                *other.offset < offset + length;
        });
    }

    GpuResponse exchange(Blob &blob)
    {
        const auto &backing = blob.buffer->backing();
        const auto fd = backing.exportHandle();
        auto view = uml::memory::acquire_shared_backing_view(fd.get(), 0, backing.size(), PROT_READ | PROT_WRITE);
        const bool pass = view && uml_native_buffer_probe_exchange(blob.buffer->native(), view.data());
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UmlVulkanMemory",
            "guest_vulkan_exchange=%{public}s", pass ? "pass" : "fail");
        return pass ? GpuResponse::okNoData : GpuResponse::errorUnspecified;
    }

    // The transport dispatches this action and receives the acknowledgement
    // before publishing the control response or processing another command.
    bool queueMappingAction(Blob &blob, std::uint64_t requestId, std::uint64_t offset, bool map)
    {
        if (pending_ || action_)
            return false;
        VhostUserSharedMemoryAction action {};
        action.type = map ? VhostUserSharedMemoryAction::Type::map : VhostUserSharedMemoryAction::Type::unmap;
        action.actionId = requestId;
        action.regionId = hostVisibleSharedMemoryRegionId;
        action.regionOffset = offset;
        action.length = blob.buffer->backing().size();
        action.writable = map;
        if (map) {
            action.descriptor = blob.buffer->backing().exportHandle();
            if (action.descriptor.get() < 0)
                return false;
        }
        pending_ = Pending{&blob, offset, requestId, map};
        action_ = std::move(action);
        return true;
    }

    std::unique_ptr<VirtioGpu2d> display_;
    std::string cacheDir_;
    std::array<Blob, UML_NATIVE_BUFFER_BLOB_COUNT + UML_NATIVE_BUFFER_SCANOUT_COUNT> blobs_;
    VulkanBlobScanout presenter_;
    std::uint32_t activeScanout_ = 0;
    bool scanoutFlushed_ = false;
    std::optional<VhostUserSharedMemoryAction> action_;
    std::optional<Pending> pending_;
    std::set<std::uint32_t> contexts_;
};

} // namespace

std::unique_ptr<VhostUserDevice> makeNativeBufferProbeGpu(
    const char *cacheDir, int pixels, int notifications)
{
    return std::make_unique<NativeBufferProbeGpu>(cacheDir, pixels, notifications);
}

} // namespace uml::ohos
