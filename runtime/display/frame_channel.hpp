// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

namespace uml::ohos {

inline constexpr std::uint32_t FrameChannelVersion = 4;
inline constexpr std::uint32_t StagingFrame = 0;
inline constexpr std::uint32_t NativeFramePresented = 1;
// Callers without a measured desktop use the default boot extent. The live
// desktop channel reserves sparse staging storage up to the scanout limit.
inline constexpr std::uint32_t ScanoutDefaultWidth = 640;
inline constexpr std::uint32_t ScanoutDefaultHeight = 480;
inline constexpr std::size_t ScanoutDefaultBytes =
    static_cast<std::size_t>(ScanoutDefaultWidth) * ScanoutDefaultHeight * sizeof(std::uint32_t);
inline constexpr std::uint32_t ScanoutMaxDimension = 4096;
inline constexpr std::uint32_t ScanoutMinResizeDimension = 64;

// The boot extent for a requested size: zero keeps the defaults, the rest
// clamps to the absolute limit. Idempotent, so both ends of the session
// (buffer allocation and worker device) can normalize independently.
struct ScanoutExtent {
    std::uint32_t width;
    std::uint32_t height;
};

inline constexpr ScanoutExtent scanoutExtent(std::uint32_t width, std::uint32_t height) noexcept
{
    return {!width ? ScanoutDefaultWidth : width <= ScanoutMaxDimension ? width : ScanoutMaxDimension,
        !height ? ScanoutDefaultHeight : height <= ScanoutMaxDimension ? height : ScanoutMaxDimension};
}

inline constexpr std::size_t scanoutBytes(std::uint32_t width, std::uint32_t height) noexcept
{
    return static_cast<std::size_t>(width) * height * sizeof(std::uint32_t);
}

inline constexpr std::size_t ScanoutCapacityBytes = scanoutBytes(ScanoutMaxDimension, ScanoutMaxDimension);

// Staging frames must fit the shared buffer. Native frames have already
// been presented and carry their actual output extent.
inline constexpr bool validScanoutExtent(std::uint32_t width, std::uint32_t height, std::uint32_t kind,
    std::uint32_t stagingWidth = ScanoutDefaultWidth, std::uint32_t stagingHeight = ScanoutDefaultHeight) noexcept
{
    return width && height && (kind == NativeFramePresented
        ? width <= ScanoutMaxDimension && height <= ScanoutMaxDimension
        : kind == StagingFrame && width <= stagingWidth && height <= stagingHeight);
}

// Native, little-endian OHOS IPC. A CPU frame is owned by the reader until
// it acknowledges the sequence. A native frame has already been submitted
// to the display and uses no shared pixel storage.
struct FrameNotice {
    std::uint64_t sequence;
    std::uint32_t version;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t kind;
    // Native frames must belong to the active surface attachment.
    std::uint32_t attachment = 0;
    std::uint32_t reserved = 0;
};
static_assert(sizeof(FrameNotice) == 32);

// App-to-worker surface update. Zero detaches the current surface. The
// rotation is the guest display rotation in quarter turns: the scanout is
// the guest logical image turned clockwise by it, and the presenter turns
// it back before handing the logical image to the window.
struct SurfaceNotice {
    std::uint64_t surfaceId;
    std::uint32_t version;
    std::uint32_t attachment;
    std::uint32_t rotation;
    std::uint32_t reserved = 0;
};
static_assert(sizeof(SurfaceNotice) == 24);

// App-to-worker preference. The guest still owns its actual mode. A
// compositor that only selects a preferred mode on connect can opt into a
// connector cycle; the normal path leaves the connector enabled.
inline constexpr std::uint32_t ResizeReconnect = 1;
struct DisplayResizeNotice {
    std::uint32_t version;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t flags;
    std::uint64_t reserved = 0;
};
static_assert(sizeof(DisplayResizeNotice) == 24);

inline constexpr bool validDisplayResize(const DisplayResizeNotice &notice) noexcept
{
    return notice.version == FrameChannelVersion && !notice.reserved &&
        !(notice.flags & ~ResizeReconnect) &&
        notice.width >= ScanoutMinResizeDimension && notice.width <= ScanoutMaxDimension &&
        notice.height >= ScanoutMinResizeDimension && notice.height <= ScanoutMaxDimension;
}

} // namespace uml::ohos
