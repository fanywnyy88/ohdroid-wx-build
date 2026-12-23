// SPDX-License-Identifier: GPL-2.0-or-later
#include "desktop_session.hpp"
#include "display/native_window.hpp"
#include "ram_backing.h"

#include <hilog/log.h>
#include <linux/input-event-codes.h>
#include <multimodalinput/oh_key_code.h>
#include <sys/mman.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>

namespace {
using namespace uml::ohos;

int Connect(DesktopFd &app, DesktopFd &worker)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0)
        return errno;
    app.reset(pair[0]);
    worker.reset(pair[1]);
    return 0;
}

int LinuxKey(int code)
{
    static constexpr int letters[] = {KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
        KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V,
        KEY_W, KEY_X, KEY_Y, KEY_Z};
    static constexpr int digits[] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};
    static constexpr int keypad[] = {KEY_KP0, KEY_KP1, KEY_KP2, KEY_KP3, KEY_KP4,
        KEY_KP5, KEY_KP6, KEY_KP7, KEY_KP8, KEY_KP9};
    if (code >= KEYCODE_A && code <= KEYCODE_Z)
        return letters[code - KEYCODE_A];
    if (code >= KEYCODE_0 && code <= KEYCODE_9)
        return digits[code - KEYCODE_0];
    if (code >= KEYCODE_NUMPAD_0 && code <= KEYCODE_NUMPAD_9)
        return keypad[code - KEYCODE_NUMPAD_0];
    if (code >= KEYCODE_F1 && code <= KEYCODE_F10)
        return KEY_F1 + code - KEYCODE_F1;
    switch (code) {
    // Android's navigation keys. Its key layout reads HOME from KEY_HOMEPAGE
    // and APP_SWITCH from evdev 0x244, so the side keys land where the
    // harness expects even though OHOS names its codes differently.
    case KEYCODE_HOME: return KEY_HOMEPAGE;
    case KEYCODE_BACK: return KEY_BACK;
    case KEYCODE_VOLUME_UP: return KEY_VOLUMEUP;
    case KEYCODE_VOLUME_DOWN: return KEY_VOLUMEDOWN;
    case KEYCODE_POWER: return KEY_POWER;
    case KEYCODE_APPSELECT: return 0x244;
    case KEYCODE_F11: return KEY_F11;
    case KEYCODE_F12: return KEY_F12;
    case KEYCODE_DPAD_UP: return KEY_UP;
    case KEYCODE_DPAD_DOWN: return KEY_DOWN;
    case KEYCODE_DPAD_LEFT: return KEY_LEFT;
    case KEYCODE_DPAD_RIGHT: return KEY_RIGHT;
    case KEYCODE_TAB: return KEY_TAB;
    case KEYCODE_SPACE: return KEY_SPACE;
    case KEYCODE_ENTER: return KEY_ENTER;
    case KEYCODE_DEL: return KEY_BACKSPACE;
    case KEYCODE_FORWARD_DEL: return KEY_DELETE;
    case KEYCODE_ESCAPE: return KEY_ESC;
    case KEYCODE_GRAVE: return KEY_GRAVE;
    case KEYCODE_MINUS: return KEY_MINUS;
    case KEYCODE_EQUALS: return KEY_EQUAL;
    case KEYCODE_LEFT_BRACKET: return KEY_LEFTBRACE;
    case KEYCODE_RIGHT_BRACKET: return KEY_RIGHTBRACE;
    case KEYCODE_BACKSLASH: return KEY_BACKSLASH;
    case KEYCODE_SEMICOLON: return KEY_SEMICOLON;
    case KEYCODE_APOSTROPHE: return KEY_APOSTROPHE;
    case KEYCODE_COMMA: return KEY_COMMA;
    case KEYCODE_PERIOD: return KEY_DOT;
    case KEYCODE_SLASH: return KEY_SLASH;
    case KEYCODE_SHIFT_LEFT: return KEY_LEFTSHIFT;
    case KEYCODE_SHIFT_RIGHT: return KEY_RIGHTSHIFT;
    case KEYCODE_CTRL_LEFT: return KEY_LEFTCTRL;
    case KEYCODE_CTRL_RIGHT: return KEY_RIGHTCTRL;
    case KEYCODE_ALT_LEFT: return KEY_LEFTALT;
    case KEYCODE_ALT_RIGHT: return KEY_RIGHTALT;
    case KEYCODE_META_LEFT: return KEY_LEFTMETA;
    case KEYCODE_META_RIGHT: return KEY_RIGHTMETA;
    case KEYCODE_CAPS_LOCK: return KEY_CAPSLOCK;
    case KEYCODE_SCROLL_LOCK: return KEY_SCROLLLOCK;
    case KEYCODE_NUM_LOCK: return KEY_NUMLOCK;
    case KEYCODE_INSERT: return KEY_INSERT;
    case KEYCODE_MOVE_HOME: return KEY_HOME;
    case KEYCODE_MOVE_END: return KEY_END;
    case KEYCODE_PAGE_UP: return KEY_PAGEUP;
    case KEYCODE_PAGE_DOWN: return KEY_PAGEDOWN;
    case KEYCODE_MENU: return KEY_COMPOSE;
    case KEYCODE_NUMPAD_DIVIDE: return KEY_KPSLASH;
    case KEYCODE_NUMPAD_MULTIPLY: return KEY_KPASTERISK;
    case KEYCODE_NUMPAD_SUBTRACT: return KEY_KPMINUS;
    case KEYCODE_NUMPAD_ADD: return KEY_KPPLUS;
    case KEYCODE_NUMPAD_DOT: return KEY_KPDOT;
    case KEYCODE_NUMPAD_ENTER: return KEY_KPENTER;
    default: return 0;
    }
}

int Send(int fd, InputReport report)
{
    if (fd < 0)
        return -ENOTCONN;
    const auto sent = send(fd, &report, sizeof(report), MSG_DONTWAIT | MSG_NOSIGNAL);
    return sent == sizeof(report) ? 0 : -(sent < 0 ? errno : EIO);
}

} // namespace

DesktopSession::~DesktopSession() { Reset(); }

void DesktopSession::Reset()
{
    if (pixels_)
        munmap(const_cast<void *>(pixels_), ScanoutCapacityBytes);
    if (current_)
        munmap(current_, ScanoutCapacityBytes);
    pixels_ = nullptr;
    current_ = nullptr;
    presented_ = {};
    receiver_ = {};
    receive_.reset(-1);
    keyboard_.reset(-1);
    mouse_.reset(-1);
    touch_.reset(-1);
}

int DesktopSession::Prepare(const char *cache, DesktopFd &frame, DesktopFd &notify,
    DesktopFd &keys, DesktopFd &pointer, DesktopFd &touch, std::uint32_t width, std::uint32_t height)
{
    const auto extent = scanoutExtent(width, height);
    width_ = extent.width;
    height_ = extent.height;
    frame.reset(uml_ohos_ram_open(cache));
    if (frame.get() < 0 || ftruncate(frame.get(), static_cast<off_t>(ScanoutCapacityBytes)) != 0)
        return errno;
    const int displayError = Connect(receive_, notify);
    const int keyError = displayError ? displayError : Connect(keyboard_, keys);
    const int pointerError = keyError ? keyError : Connect(mouse_, pointer);
    const int touchError = pointerError ? pointerError : Connect(touch_, touch);
    if (touchError)
        return touchError;
    // mmap reserves the full range without touching unused pages at boot.
    void *snapshot = mmap(nullptr, ScanoutCapacityBytes, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (snapshot == MAP_FAILED)
        return errno;
    current_ = snapshot;
    const void *pixels = mmap(nullptr, ScanoutCapacityBytes, PROT_READ, MAP_SHARED, frame.get(), 0);
    if (pixels == MAP_FAILED)
        return errno;
    pixels_ = pixels;
    receiver_.setExtent(ScanoutMaxDimension, ScanoutMaxDimension);
    return 0;
}

int DesktopSession::Present(std::uint64_t surface, int width, int height, std::uint32_t rotation,
    bool repaint)
{
    if (!pixels_)
        return -ENOTCONN;
    const auto fd = receive_.get();
    const int surfaceStatus = receiver_.setSurface(fd, surface, rotation);
    if (surfaceStatus || !surface)
        return surfaceStatus;
    // The worker announces every presented native frame; drain the queue so
    // the announcements do not back up behind this poll. When nothing new
    // arrived the single-shot outcome stands: -EAGAIN without a repaint, the
    // last frame blitted again with one.
    const auto before = receiver_.presentedFrames();
    auto accepted = before;
    int error;
    for (;;) {
        error = receiver_.receive(fd, pixels_, current_, repaint);
        if (error == -EAGAIN) {
            if (accepted == before)
                return -EAGAIN;
            break;
        }
        if (error)
            return error;
        const auto now = receiver_.presentedFrames();
        if (now == accepted)
            break; // the staging ack or the repaint re-blit: nothing new
        accepted = now;
        repaint = false;
    }
    const auto &frame = receiver_.frame();
    if (frame.kind == NativeFramePresented) {
        if (frame.width != presented_.width || frame.height != presented_.height)
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLDisplay", "native_frame size=%{public}ux%{public}u",
                frame.width, frame.height);
        presented_ = {frame.width, frame.height};
        return 0;
    }
    const int blit = PresentCpuFrame(surface, width, height, static_cast<const std::uint32_t *>(current_),
        frame.width, frame.height);
    if (!blit)
        presented_ = {frame.width, frame.height};
    return -blit;
}

int DesktopSession::RequestResize(std::uint32_t width, std::uint32_t height, bool reconnect)
{
    if (receive_.get() < 0)
        return -ENOTCONN;
    return receiver_.requestResize(receive_.get(),
        {FrameChannelVersion, width, height, reconnect ? ResizeReconnect : 0});
}

int DesktopSession::Input(InputAction action, int first, int second)
{
    switch (action) {
    case InputAction::Key:
        if (const int key = LinuxKey(first))
            return Send(keyboard_.get(), {action, key, second});
        return -ENOTSUP;
    case InputAction::Button:
    case InputAction::TouchButton: {
        static constexpr int buttons[] = {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE};
        if (first < 0 || first >= static_cast<int>(sizeof(buttons) / sizeof(buttons[0])))
            return -EINVAL;
        // Touch buttons ride the same device as the absolute motion so the
        // guest observes the coordinate before the press; a button on the
        // relative device could overtake the position and click at the old
        // cursor.
        DesktopFd &device = action == InputAction::TouchButton ? touch_ : mouse_;
        return Send(device.get(), {action, buttons[first], second});
    }
    case InputAction::Motion:
    case InputAction::Wheel:
        return Send(mouse_.get(), {action, first, second});
    case InputAction::MotionAbs: {
        // Virtio input axes are fixed when the guest registers the device.
        // Keep the same normalized position when the active scanout changes.
        const auto axis = [](int point, std::uint32_t active, std::uint32_t boot) {
            if (active < 2 || active == boot)
                return point;
            const auto clamped = std::clamp(point, 0, static_cast<int>(active - 1));
            return static_cast<int>((static_cast<std::int64_t>(clamped) * (boot - 1) +
                (active - 1) / 2) / (active - 1));
        };
        return Send(touch_.get(), {action, axis(first, presented_.width, width_),
            axis(second, presented_.height, height_)});
    }
    case InputAction::ReleaseAll: {
        const int keyError = Send(keyboard_.get(), {action, 0, 0});
        const int mouseError = Send(mouse_.get(), {action, 0, 0});
        const int touchError = Send(touch_.get(), {action, 0, 0});
        return keyError ? keyError : mouseError ? mouseError : touchError;
    }
    }
    return -EINVAL;
}
