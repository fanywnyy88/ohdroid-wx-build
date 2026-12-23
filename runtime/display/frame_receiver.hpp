// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "frame_channel.hpp"

#include <cerrno>
#include <cstring>
#include <sys/socket.h>

namespace uml::ohos {

// Owned by the app's UI thread. The caller owns the socket, the mapped
// staging area and the equally sized CPU snapshot.
class FrameReceiver {
public:
    // Bounds the staging CPU frames this receiver accepts: the caller passes
    // the shared buffer's extent before the first receive. Defaults to
    // the frame_channel defaults for callers without a configured extent.
    void setExtent(std::uint32_t width, std::uint32_t height) noexcept
    {
        stagingWidth_ = width;
        stagingHeight_ = height;
    }

    int setSurface(int fd, std::uint64_t surfaceId, std::uint32_t rotation) noexcept
    {
        if (rotation > 3)
            return -EINVAL;
        if (surface_.surfaceId == surfaceId && surface_.rotation == rotation)
            return 0;
        auto attachment = surface_.attachment + 1;
        if (!attachment)
            attachment = 1;
        const SurfaceNotice next{surfaceId, FrameChannelVersion, attachment, rotation, 0};
        if (const int error = sendPacket(fd, &next, sizeof(next)); error)
            return error;
        surface_ = next;
        if (frame_.kind == NativeFramePresented)
            frame_ = {};
        return 0;
    }

    int requestResize(int fd, const DisplayResizeNotice &notice) noexcept
    {
        if (!validDisplayResize(notice))
            return -EINVAL;
        return sendPacket(fd, &notice, sizeof(notice));
    }

    int receive(int fd, const void *staging, void *snapshot, bool repaint) noexcept
    {
        if (pendingAck_)
            return acknowledge(fd);

        FrameNotice frame{};
        ssize_t length;
        do {
            length = recv(fd, &frame, sizeof(frame), MSG_DONTWAIT | MSG_TRUNC);
        } while (length < 0 && errno == EINTR);
        if (length < 0)
            return errno == EAGAIN && repaint && frame_.sequence ? 0 : -errno;
        if (!length)
            return -EPIPE;

        if (static_cast<std::size_t>(length) != sizeof(frame) || frame.version != FrameChannelVersion ||
            frame.reserved || frame.sequence <= sequence_ ||
            !validScanoutExtent(frame.width, frame.height, frame.kind, stagingWidth_, stagingHeight_))
            return -EPROTO;
        if (frame.kind == NativeFramePresented) {
            if (!frame.attachment)
                return -EPROTO;
            sequence_ = frame.sequence;
            if (!surface_.surfaceId || frame.attachment != surface_.attachment)
                return -EAGAIN;
            frame_ = frame;
            ++presentedFrames_;
            return 0;
        }
        if (frame.attachment)
            return -EPROTO;

        std::memcpy(snapshot, staging, frame.width * frame.height * sizeof(std::uint32_t));
        sequence_ = frame.sequence;
        ++presentedFrames_;
        frame_ = frame;
        pendingAck_ = frame.sequence;
        return acknowledge(fd);
    }

    const FrameNotice &frame() const noexcept { return frame_; }

    // Frames accepted since the channel connected, one per new-sequence
    // FrameNotice: a native present on the GPU path, a staging publish on the
    // CPU path. The session statistics read the delta as the frame rate.
    std::uint64_t presentedFrames() const noexcept { return presentedFrames_; }

private:
    static int sendPacket(int fd, const void *data, std::size_t size) noexcept
    {
        ssize_t sent;
        do {
            sent = send(fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
        if (sent < 0)
            return -errno;
        return static_cast<std::size_t>(sent) == size ? 0 : -EIO;
    }

    int acknowledge(int fd) noexcept
    {
        if (const int error = sendPacket(fd, &pendingAck_, sizeof(pendingAck_)); error)
            return error;
        pendingAck_ = 0;
        return 0;
    }

    SurfaceNotice surface_{};
    FrameNotice frame_{};
    std::uint64_t sequence_ = 0;
    std::uint64_t presentedFrames_ = 0;
    std::uint64_t pendingAck_ = 0;
    std::uint32_t stagingWidth_ = ScanoutDefaultWidth;
    std::uint32_t stagingHeight_ = ScanoutDefaultHeight;
};

} // namespace uml::ohos
