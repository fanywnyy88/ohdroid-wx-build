// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "display/frame_receiver.hpp"
#include "virtio/input_channel.hpp"

#include <unistd.h>

class DesktopFd {
public:
    DesktopFd() = default;
    ~DesktopFd() { reset(); }
    DesktopFd(const DesktopFd &) = delete;
    DesktopFd &operator=(const DesktopFd &) = delete;
    int get() const { return fd_; }
    void reset(int fd = -1)
    {
        if (fd_ >= 0)
            close(fd_);
        fd_ = fd;
    }

private:
    int fd_{-1};
};

class DesktopSession {
public:
    ~DesktopSession();
    void Reset();
    // width/height carry the session's boot desktop extent in pixels; they
    // are normalized here, so zero keeps the frame_channel default.
    int Prepare(const char *cache, DesktopFd &frame, DesktopFd &notify, DesktopFd &keys, DesktopFd &pointer,
        DesktopFd &touch, std::uint32_t width, std::uint32_t height);
    int Present(std::uint64_t surface, int width, int height, std::uint32_t rotation, bool repaint);
    int RequestResize(std::uint32_t width, std::uint32_t height, bool reconnect);
    uml::ohos::ScanoutExtent PresentedExtent() const noexcept { return presented_; }
    // Frames the worker presented since the channel connected, native ones on
    // the GPU path included: the app reads the delta as the guest frame rate.
    std::uint64_t PresentedFrames() const noexcept { return receiver_.presentedFrames(); }
    int Input(uml::ohos::InputAction action, int first, int second);

private:
    const void *pixels_{};
    void *current_{};
    uml::ohos::FrameReceiver receiver_;
    DesktopFd receive_;
    DesktopFd keyboard_;
    DesktopFd mouse_;
    DesktopFd touch_;
    std::uint32_t width_ = uml::ohos::ScanoutDefaultWidth;
    std::uint32_t height_ = uml::ohos::ScanoutDefaultHeight;
    uml::ohos::ScanoutExtent presented_{};
};
