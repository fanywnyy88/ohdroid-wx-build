// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpu_2d.hpp"
#include "gpu_edid.hpp"
#include "display/frame_channel.hpp"
#include "protocol.hpp"
#include "vhost_user_device.hpp"

#include <hilog/log.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <new>
#include <optional>
#include <string>
#include <system_error>

namespace uml::ohos {
namespace {

using namespace uml::virtio;
using namespace uml::gpu::protocol;

// Multiple desktop swapchains can coexist. Bound both their pixel storage
// and the number of resources, including small cursor and auxiliary buffers.
constexpr std::uint32_t MaximumResourceDimension = ScanoutMaxDimension;
constexpr std::size_t MaximumResources = 128;
constexpr std::size_t MaximumResourceBytes = 512 * 1024 * 1024;

class FramePublisher final {
public:
    FramePublisher(int pixels, int notifications, std::uint32_t width, std::uint32_t height)
        : notifications_(notifications), width_(width), height_(height),
          bytes_(scanoutBytes(width, height))
    {
        struct stat status {};
        if (fstat(pixels, &status) < 0)
            throw std::system_error(errno, std::generic_category(),
                "stat of the scanout buffer for " + std::to_string(width) + "x" + std::to_string(height));
        if (status.st_size == static_cast<off_t>(ScanoutCapacityBytes)) {
            width_ = height_ = ScanoutMaxDimension;
            bytes_ = ScanoutCapacityBytes;
        }
        if (status.st_size != static_cast<off_t>(bytes_))
            throw std::system_error(EINVAL, std::generic_category(),
                "scanout buffer length: expected " + std::to_string(bytes_) + " got " +
                std::to_string(status.st_size) + " for " + std::to_string(width) + "x" +
                std::to_string(height));
        auto *memory = mmap(nullptr, bytes_, PROT_WRITE, MAP_SHARED, pixels, 0);
        if (memory == MAP_FAILED)
            throw std::system_error(errno, std::generic_category(), "mapping the scanout buffer");
        pixels_ = static_cast<std::uint32_t *>(memory);
    }

    ~FramePublisher() { munmap(pixels_, bytes_); }

    int eventDescriptor() const noexcept { return notifications_; }
    bool accepts(std::uint32_t width, std::uint32_t height) const noexcept
    {
        return validScanoutExtent(width, height, StagingFrame, width_, height_);
    }
    bool supportsResize() const noexcept { return bytes_ == ScanoutCapacityBytes; }
    [[nodiscard]] std::uint64_t surfaceId() const noexcept { return surface_.surfaceId; }
    [[nodiscard]] std::uint32_t displayRotation() const noexcept { return surface_.rotation; }
    void notifyNativeFrame(std::uint32_t width, std::uint32_t height)
    {
        // One announcement per presented native frame, same extent or not:
        // the app reads the announcement count as the guest's frame rate.
        if (surface_.surfaceId) {
            const GpuRectangle frame{0, 0, width, height};
            notify(frame, NativeFramePresented);
        }
    }
    void discardPending() noexcept { pendingArea_ = {}; }

    void publish(std::span<const std::uint32_t> source, std::uint32_t pitch, GpuRectangle area)
    {
        if (notifications_ < 0 || !accepts(area.width, area.height))
            return;
        // Preserve the last flushed image while the reader owns the shared frame.
        if (awaitingAck_) {
            const auto count = static_cast<std::size_t>(area.width) * area.height;
            if (count > pendingPixels_.size())
                pendingPixels_.resize(count);
        }
        auto *target = awaitingAck_ ? pendingPixels_.data() : pixels_;
        for (std::uint32_t y = 0; y < area.height; ++y) {
            const auto *row = source.data() + (area.y + y) * pitch + area.x;
            auto *out = target + y * area.width;
            for (std::uint32_t x = 0; x < area.width; ++x)
                out[x] = row[x] | 0xff000000;
        }
        if (awaitingAck_)
            pendingArea_ = area;
        else
            notify(area);
    }

    std::optional<DisplayResizeNotice> drainEventSource()
    {
        std::array<std::byte, sizeof(DisplayResizeNotice)> packet{};
        const auto length = recv(notifications_, packet.data(), packet.size(), MSG_DONTWAIT | MSG_TRUNC);
        if (length < 0 && (errno == EAGAIN || errno == EINTR))
            return {};
        if (length <= 0) {
            notifications_ = -1;
            surface_ = {};
            return {};
        }
        if (length == sizeof(DisplayResizeNotice) && supportsResize()) {
            DisplayResizeNotice message{};
            std::memcpy(&message, packet.data(), sizeof(message));
            if (validDisplayResize(message))
                return message;
        }
        if (length == sizeof(SurfaceNotice)) {
            SurfaceNotice message{};
            std::memcpy(&message, packet.data(), sizeof(message));
            if (message.version == FrameChannelVersion && message.attachment && message.rotation <= 3 &&
                !message.reserved &&
                (surface_.surfaceId != message.surfaceId || surface_.attachment != message.attachment)) {
                surface_ = message;
            }
            return {};
        }
        std::uint64_t ack = 0;
        if (length != sizeof(ack) || !awaitingAck_)
            return {};
        std::memcpy(&ack, packet.data(), sizeof(ack));
        if (ack != awaitingAck_)
            return {};

        awaitingAck_ = 0;
        if (pendingArea_.width) {
            std::copy_n(pendingPixels_.data(), pendingArea_.width * pendingArea_.height, pixels_);
            notify(pendingArea_);
            discardPending();
        }
        return {};
    }

private:
    bool notify(GpuRectangle area, std::uint32_t kind = StagingFrame)
    {
        if (notifications_ < 0)
            return false;
        const FrameNotice notice{sequence_ + 1, FrameChannelVersion, area.width, area.height, kind,
            kind == NativeFramePresented ? surface_.attachment : 0};
        ssize_t length;
        do {
            length = send(notifications_, &notice, sizeof(notice), MSG_DONTWAIT | MSG_NOSIGNAL);
        } while (length < 0 && errno == EINTR);
        if (length < 0 || static_cast<std::size_t>(length) != sizeof(notice)) {
            if (kind == StagingFrame || length >= 0 || errno != EAGAIN)
                notifications_ = -1;
            return false;
        }
        sequence_ = notice.sequence;
        if (kind == StagingFrame) {
            awaitingAck_ = sequence_;
        }
        if (sequence_ == 1 || sequence_ % 8 == 0) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLGpu2d",
                "scanout seq=%{public}llu width=%{public}u height=%{public}u",
                static_cast<unsigned long long>(sequence_), area.width, area.height);
        }
        return true;
    }

    int notifications_;
    std::uint32_t width_;
    std::uint32_t height_;
    std::size_t bytes_;
    std::vector<std::uint32_t> pendingPixels_;
    std::uint32_t *pixels_ = nullptr;
    GpuRectangle pendingArea_ {};
    std::uint64_t sequence_ = 0;
    std::uint64_t awaitingAck_ = 0;
    SurfaceNotice surface_{};
};

bool fits(GpuRectangle rect, std::uint32_t width, std::uint32_t height)
{
    return rect.width && rect.height && rect.x < width && rect.y < height &&
        rect.width <= width - rect.x && rect.height <= height - rect.y;
}

struct Resource {
    std::uint32_t width;
    std::uint32_t height;
    std::vector<std::uint32_t> pixels;
    std::vector<std::span<const std::uint8_t>> backing;
    std::size_t backingBytes = 0;
};

class Gpu2dDevice final : public VirtioGpu2d {
public:
    Gpu2dDevice(int pixels, int notifications, std::uint32_t width, std::uint32_t height,
        std::uint32_t displayDpi)
        : publisher_(pixels, notifications, width, height), preferred_{width, height}, displayDpi_(displayDpi)
    {
    }

    const char *name() const noexcept override { return "OHOS Virtio-GPU 2D"; }
    std::uint64_t features() const noexcept override { return displayDpi_ ? virtioGpuFeatureEdid : 0; }
    std::size_t queueCount() const noexcept override { return gpuQueueCount; }
    bool hasResource(std::uint32_t id) const noexcept override { return resources_.contains(id); }

    std::vector<std::uint8_t> configuration() const override
    {
        return toBytes(GpuConfig{events_, 0, 1, 0});
    }

    void writeConfiguration(std::uint32_t offset, std::uint32_t,
        std::span<const std::uint8_t> bytes) override
    {
        constexpr auto clearOffset = offsetof(GpuConfig, eventsClear);
        if (offset < clearOffset || offset >= clearOffset + sizeof(std::uint32_t) ||
            bytes.size() > clearOffset + sizeof(std::uint32_t) - offset)
            return;
        std::uint32_t cleared = 0;
        std::memcpy(reinterpret_cast<std::uint8_t *>(&cleared) + offset - clearOffset,
            bytes.data(), bytes.size());
        if (disconnected_ && (events_ & cleared & gpuEventDisplay)) {
            // Linux has sent the hotplug event by the time it clears the bit.
            // Give compositors time to process it if no disable commit arrives.
            reconnectAfter_ = Clock::now() + std::chrono::milliseconds(750);
        }
        events_ &= ~cleared;
    }

    bool answersKicksBeforeRunning() const noexcept override { return true; }
    void setGuestMapper(GuestMapper mapper) override { mapping_ = std::move(mapper); }
    int eventDescriptor() const noexcept override { return publisher_.eventDescriptor(); }
    void drainEventSource() override
    {
        const auto request = publisher_.drainEventSource();
        if (!request)
            return;
        if (!disconnected_ && request->width == preferred_.width && request->height == preferred_.height)
            pendingResize_.reset();
        else
            pendingResize_ = request;
    }
    std::uint64_t surfaceId() const noexcept override { return publisher_.surfaceId(); }
    std::uint32_t displayRotation() const noexcept override { return publisher_.displayRotation(); }
    void notifyNativeFrame(std::uint32_t width, std::uint32_t height) override
    {
        publisher_.notifyNativeFrame(width, height);
    }
    void disableScanout() noexcept override { updateScanout(invalidResourceId, {}); }

    bool configChangePending() const noexcept override
    {
        return announce_ || pendingResize_.has_value();
    }

    bool claimConfigChange() noexcept override
    {
        if (announce_)
            return true;
        if (!pendingResize_ || events_)
            return false;
        // The transport polls withheld changes. Serialize both halves of a
        // connector cycle with the guest's acknowledgement of the first.
        if (disconnected_) {
            if (!guestDisabled_ && Clock::now() < reconnectAfter_)
                return false;
            disconnected_ = false;
        } else if (pendingResize_->flags & ResizeReconnect) {
            disconnected_ = true;
            guestDisabled_ = false;
            events_ = gpuEventDisplay;
            announce_ = true;
            return true;
        }
        preferred_ = {pendingResize_->width, pendingResize_->height};
        pendingResize_.reset();
        events_ = gpuEventDisplay;
        announce_ = true;
        return true;
    }

    void clearConfigChange() noexcept override { announce_ = false; }

    void reset() noexcept override
    {
        resources_.clear();
        resourceBytes_ = 0;
        updateScanout(invalidResourceId, {});
        if (pendingResize_)
            preferred_ = {pendingResize_->width, pendingResize_->height};
        pendingResize_.reset();
        disconnected_ = guestDisabled_ = announce_ = false;
        events_ = 0;
    }

    VhostUserQueueResult processQueue(std::uint32_t queue, std::uint64_t,
        std::span<const std::uint8_t> request, std::size_t capacity) override
    {
        if (queue != gpuControlQueue || request.size() < sizeof(GpuControlHeader) ||
            capacity < sizeof(GpuControlHeader))
            return {VhostUserQueueAction::complete, {}};

        const auto header = fromBytes<GpuControlHeader>(request);
        const auto command = static_cast<GpuCommand>(header.type);
        std::vector<std::uint8_t> reply;
        if (command == GpuCommand::getDisplayInfo && capacity >= sizeof(GpuDisplayInfo)) {
            GpuDisplayInfo info {};
            info.header = response(header, GpuResponse::okDisplayInfo);
            info.modes[0] = {{0, 0, preferred_.width, preferred_.height},
                disconnected_ ? 0U : enabledDisplayMode, 0};
            reply = toBytes(info);
        } else if (command == GpuCommand::getEdid && displayDpi_ &&
            request.size() == sizeof(GpuGetEdid) && capacity >= sizeof(GpuEdid)) {
            reply = readEdid(fromBytes<GpuGetEdid>(request));
        } else {
            GpuResponse status;
            try {
                status = dispatch(command, request);
            } catch (const std::bad_alloc &) {
                status = GpuResponse::errorOutOfMemory;
            }
            if (status != GpuResponse::okNoData) {
                OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLGpu2d",
                    "command=%{public}x response=%{public}x", header.type, static_cast<std::uint32_t>(status));
            }
            reply = toBytes(response(header, status));
        }
        return {VhostUserQueueAction::complete, std::move(reply)};
    }

private:
    std::vector<std::uint8_t> readEdid(const GpuGetEdid &request) const
    {
        if (request.scanoutId != primaryScanoutId)
            return toBytes(response(request.header, GpuResponse::errorInvalidScanout));
        if (!preferred_.width || !preferred_.height ||
            preferred_.width > maximumEdidDimension || preferred_.height > maximumEdidDimension)
            return toBytes(response(request.header, GpuResponse::errorInvalidParameter));
        GpuEdid answer{};
        answer.header = response(request.header, GpuResponse::okEdid);
        answer.size = baseEdidSize;
        const auto edid = uml::gpu::makeEdid(preferred_.width, preferred_.height, displayDpi_, 60);
        std::copy(edid.begin(), edid.end(), answer.edid.begin());
        return toBytes(answer);
    }

    static GpuControlHeader response(GpuControlHeader request, GpuResponse status)
    {
        auto flags = request.flags & (gpuFlagFence | gpuFlagInfoRingIndex);
        return {static_cast<std::uint32_t>(status), flags, flags & gpuFlagFence ? request.fenceId : 0,
            request.contextId, request.ringIndex, {}};
    }

    GpuResponse dispatch(GpuCommand command, std::span<const std::uint8_t> request)
    {
        switch (command) {
        case GpuCommand::resourceCreate2d:
            if (request.size() == sizeof(GpuResourceCreate2d))
                return create(fromBytes<GpuResourceCreate2d>(request));
            break;
        case GpuCommand::resourceAttachBacking:
            if (request.size() >= sizeof(GpuAttachBacking))
                return attach(fromBytes<GpuAttachBacking>(request), request.subspan(sizeof(GpuAttachBacking)));
            break;
        case GpuCommand::resourceDetachBacking:
        case GpuCommand::resourceUnref:
            if (request.size() == sizeof(GpuResourceReference))
                return release(fromBytes<GpuResourceReference>(request).resourceId, command);
            break;
        case GpuCommand::transferToHost2d:
            if (request.size() == sizeof(GpuTransferToHost2d))
                return transfer(fromBytes<GpuTransferToHost2d>(request));
            break;
        case GpuCommand::setScanout:
            if (request.size() == sizeof(GpuSetScanout))
                return setScanout(fromBytes<GpuSetScanout>(request));
            break;
        case GpuCommand::resourceFlush:
            if (request.size() == sizeof(GpuResourceFlush))
                return flush(fromBytes<GpuResourceFlush>(request));
            break;
        default:
            break;
        }
        return GpuResponse::errorInvalidParameter;
    }

    GpuResponse create(GpuResourceCreate2d command)
    {
        if (!command.resourceId || resources_.contains(command.resourceId))
            return GpuResponse::errorInvalidResource;
        if (!command.width || !command.height || command.width > MaximumResourceDimension ||
            command.height > MaximumResourceDimension ||
            (command.format != static_cast<std::uint32_t>(GpuFormat::b8g8r8x8Unorm) &&
             command.format != static_cast<std::uint32_t>(GpuFormat::b8g8r8a8Unorm)))
            return GpuResponse::errorInvalidParameter;
        const auto bytes = scanoutBytes(command.width, command.height);
        if (resources_.size() >= MaximumResources || bytes > MaximumResourceBytes - resourceBytes_)
            return GpuResponse::errorOutOfMemory;
        const std::uint32_t id = command.resourceId;
        resources_.emplace(id, Resource{command.width, command.height,
            std::vector<std::uint32_t>(bytes / sizeof(std::uint32_t)), {}, 0});
        resourceBytes_ += bytes;
        return GpuResponse::okNoData;
    }

    GpuResponse attach(GpuAttachBacking command, std::span<const std::uint8_t> entries)
    {
        auto found = resources_.find(command.resourceId);
        if (found == resources_.end())
            return GpuResponse::errorInvalidResource;
        if (!mapping_ || !command.entryCount || command.entryCount > maximumResourceBackingEntries ||
            entries.size() != command.entryCount * sizeof(GpuMemoryEntry) || !found->second.backing.empty())
            return GpuResponse::errorInvalidParameter;

        std::vector<std::span<const std::uint8_t>> backing;
        backing.reserve(command.entryCount);
        std::size_t length = 0;
        for (std::size_t offset = 0; offset < entries.size(); offset += sizeof(GpuMemoryEntry)) {
            const auto entry = fromBytes<GpuMemoryEntry>(entries.subspan(offset));
            if (!entry.length || entry.length > std::numeric_limits<std::size_t>::max() - length)
                return GpuResponse::errorInvalidParameter;
            auto region = mapping_(entry.address, entry.length);
            if (region.size() != entry.length)
                return GpuResponse::errorInvalidParameter;
            backing.emplace_back(region);
            length += region.size();
        }
        found->second.backing = std::move(backing);
        found->second.backingBytes = length;
        return GpuResponse::okNoData;
    }

    GpuResponse release(std::uint32_t id, GpuCommand command)
    {
        auto found = resources_.find(id);
        if (found == resources_.end())
            return GpuResponse::errorInvalidResource;
        if (command == GpuCommand::resourceDetachBacking) {
            found->second.backing.clear();
            found->second.backingBytes = 0;
        } else {
            if (scanout_ == id)
                updateScanout(invalidResourceId, {});
            resourceBytes_ -= found->second.pixels.size() * sizeof(std::uint32_t);
            resources_.erase(found);
        }
        return GpuResponse::okNoData;
    }

    GpuResponse transfer(GpuTransferToHost2d command)
    {
        auto found = resources_.find(command.resourceId);
        if (found == resources_.end())
            return GpuResponse::errorInvalidResource;
        auto &resource = found->second;
        const auto rect = command.rectangle;
        if (!fits(rect, resource.width, resource.height))
            return GpuResponse::errorInvalidParameter;
        const std::size_t pitch = resource.width * gpuBytesPerPixel;
        const std::size_t rowBytes = rect.width * gpuBytesPerPixel;
        const std::size_t length = (rect.height - 1) * pitch + rowBytes;
        if (command.offset > resource.backingBytes || length > resource.backingBytes - command.offset)
            return GpuResponse::errorInvalidParameter;

        std::size_t index = 0;
        std::size_t start = 0;
        auto *pixels = reinterpret_cast<std::uint8_t *>(resource.pixels.data());
        for (std::uint32_t y = 0; y < rect.height; ++y) {
            std::size_t offset = command.offset + y * pitch;
            auto *target = pixels + (rect.y + y) * pitch + rect.x * gpuBytesPerPixel;
            for (std::size_t remaining = rowBytes; remaining;) {
                while (offset - start >= resource.backing[index].size())
                    start += resource.backing[index++].size();
                const auto part = resource.backing[index].subspan(offset - start);
                const auto count = std::min(remaining, part.size());
                std::memcpy(target, part.data(), count);
                target += count;
                offset += count;
                remaining -= count;
            }
        }
        return GpuResponse::okNoData;
    }

    GpuResponse setScanout(GpuSetScanout command)
    {
        if (command.scanoutId != primaryScanoutId)
            return GpuResponse::errorInvalidScanout;
        if (command.resourceId == invalidResourceId) {
            guestDisabled_ = disconnected_;
            updateScanout(invalidResourceId, {});
            return GpuResponse::okNoData;
        }
        auto found = resources_.find(command.resourceId);
        if (found == resources_.end())
            return GpuResponse::errorInvalidResource;
        if (!fits(command.rectangle, found->second.width, found->second.height) ||
            !publisher_.accepts(command.rectangle.width, command.rectangle.height))
            return GpuResponse::errorInvalidParameter;
        updateScanout(command.resourceId, command.rectangle);
        return GpuResponse::okNoData;
    }

    void updateScanout(std::uint32_t id, GpuRectangle area) noexcept
    {
        if (scanout_ != id || visible_.x != area.x || visible_.y != area.y ||
            visible_.width != area.width || visible_.height != area.height)
            publisher_.discardPending();
        scanout_ = id;
        visible_ = area;
    }

    GpuResponse flush(GpuResourceFlush command)
    {
        auto found = resources_.find(command.resourceId);
        if (found == resources_.end())
            return GpuResponse::errorInvalidResource;
        auto &resource = found->second;
        if (!fits(command.rectangle, resource.width, resource.height))
            return GpuResponse::errorInvalidParameter;
        if (scanout_ == command.resourceId)
            publisher_.publish(resource.pixels, resource.width, visible_);
        return GpuResponse::okNoData;
    }

    FramePublisher publisher_;
    GuestMapper mapping_;
    std::map<std::uint32_t, Resource> resources_;
    std::size_t resourceBytes_ = 0;
    std::uint32_t scanout_ = invalidResourceId;
    GpuRectangle visible_ {};

    using Clock = std::chrono::steady_clock;
    ScanoutExtent preferred_;
    const std::uint32_t displayDpi_;
    std::optional<DisplayResizeNotice> pendingResize_;
    Clock::time_point reconnectAfter_{};
    std::uint32_t events_{};
    bool disconnected_{};
    bool guestDisabled_{};
    bool announce_{};
};

} // namespace

std::unique_ptr<VirtioGpu2d> makeVirtioGpu2d(int pixels, int notifications, std::uint32_t scanoutWidth,
    std::uint32_t scanoutHeight, std::uint32_t displayDpi)
{
    const auto extent = scanoutExtent(scanoutWidth, scanoutHeight);
    return std::make_unique<Gpu2dDevice>(pixels, notifications, extent.width, extent.height, displayDpi);
}

} // namespace uml::ohos
