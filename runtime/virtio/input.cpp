// SPDX-License-Identifier: GPL-2.0-or-later
#include "input.hpp"
#include "input_channel.hpp"
#include "vhost_user_device.hpp"

#include <linux/input-event-codes.h>
#include <linux/virtio_input.h>
#include <sys/socket.h>

#include <algorithm>
#include <bitset>
#include <cerrno>
#include <deque>
#include <string_view>

namespace uml::ohos {
namespace {
using namespace uml::virtio;

class VirtioInput final : public VhostUserDevice {
public:
    VirtioInput(InputDevice type, int source, std::uint32_t width, std::uint32_t height)
        : keyboard_(type == InputDevice::Keyboard || type == InputDevice::SystemKeys),
          systemKeys_(type == InputDevice::SystemKeys), touch_(type == InputDevice::Touch),
          touchscreen_(type == InputDevice::Touchscreen), source_(source), width_(width), height_(height)
    {
    }

    const char *name() const noexcept override
    {
        return systemKeys_ ? "UML System Keys" : keyboard_ ? "UML Keyboard" :
            touchscreen_ ? "UML Touchscreen" : touch_ ? "UML Touch" : "UML Mouse";
    }
    std::uint64_t features() const noexcept override { return 0; }
    std::size_t queueCount() const noexcept override { return 2; }
    int eventDescriptor() const noexcept override { return source_; }

    std::vector<std::uint8_t> configuration() const override
    {
        virtio_input_config config{};
        config.select = select_;
        config.subsel = subselect_;
        switch (select_) {
        case VIRTIO_INPUT_CFG_ID_NAME: {
            const std::string_view label(name());
            config.size = label.size();
            std::copy(label.begin(), label.end(), config.u.string);
            break;
        }
        case VIRTIO_INPUT_CFG_ID_DEVIDS:
            config.size = sizeof(config.u.ids);
            config.u.ids = {0x06, 0, static_cast<__le16>(keyboard_ ? 1 : touch_ ? 3 : 2), 1}; // BUS_VIRTUAL
            break;
        case VIRTIO_INPUT_CFG_PROP_BITS:
            // Android classifies a device by its advertised bits, not by its
            // name: a direct touchscreen needs INPUT_PROP_DIRECT and the
            // multi-touch axes, while the Linux products' absolute pointer
            // keeps INPUT_PROP_POINTER so libinput moves the cursor before a
            // click instead of routing touch events XWayland/Wine ignores.
            if (touchscreen_)
                setBit(config, INPUT_PROP_DIRECT);
            else if (touch_)
                setBit(config, INPUT_PROP_POINTER);
            break;
        case VIRTIO_INPUT_CFG_EV_BITS:
            if (subselect_ == EV_KEY) {
                if (touchscreen_) {
                    setBit(config, BTN_TOUCH);
                } else {
                    for (std::uint16_t code = 1; code < held_.size(); ++code) {
                        if (acceptsKey(code))
                            setBit(config, code);
                    }
                }
            } else if (!keyboard_ && !touch_ && !touchscreen_ && subselect_ == EV_REL) {
                for (const auto code : {REL_X, REL_Y, REL_HWHEEL, REL_WHEEL})
                    setBit(config, code);
            } else if (touchscreen_ && subselect_ == EV_ABS) {
                for (const auto code : {ABS_X, ABS_Y, ABS_MT_SLOT, ABS_MT_POSITION_X,
                         ABS_MT_POSITION_Y, ABS_MT_TOOL_TYPE, ABS_MT_TRACKING_ID})
                    setBit(config, code);
            } else if (touch_ && subselect_ == EV_ABS) {
                setBit(config, ABS_X);
                setBit(config, ABS_Y);
            }
            break;
        case VIRTIO_INPUT_CFG_ABS_INFO:
            if (touchscreen_ && absoluteInfo(config))
                break;
            if (touch_ && (subselect_ == ABS_X || subselect_ == ABS_Y)) {
                const std::uint32_t extent = subselect_ == ABS_X ? width_ : height_;
                config.size = sizeof(config.u.abs);
                config.u.abs = {0, extent > 0 ? static_cast<__le32>(extent - 1) : __le32{0}, 0, 0, 1};
            }
            break;
        }
        return toBytes(config);
    }

    void writeConfiguration(std::uint32_t offset, std::uint32_t, std::span<const std::uint8_t> bytes) override
    {
        if (offset == 0 && !bytes.empty())
            select_ = bytes.front();
        if (offset <= 1 && bytes.size() > 1 - offset)
            subselect_ = bytes[1 - offset];
    }

    void reset() noexcept override
    {
        select_ = subselect_ = 0;
        pending_.clear();
        held_.reset();
        touchDown_ = false;
        trackingId_ = -1;
    }

    void drainEventSource() override
    {
        for (unsigned i = 0; source_ >= 0 && i < 64; ++i) {
            InputReport input{};
            const auto size = recv(source_, &input, sizeof(input), MSG_DONTWAIT | MSG_TRUNC);
            if (size < 0 && (errno == EAGAIN || errno == EINTR))
                break;
            if (size <= 0) {
                source_ = -1;
                release();
                break;
            }
            if (size == sizeof(input))
                enqueue(input);
        }
    }

    VhostUserQueueResult processQueue(std::uint32_t index, std::uint64_t,
        std::span<const std::uint8_t>, std::size_t capacity) override
    {
        if (index != 0 || capacity < sizeof(virtio_input_event))
            return {VhostUserQueueAction::complete, {}};
        if (pending_.empty())
            return {};
        const auto event = pending_.front();
        pending_.pop_front();
        if (event.type == EV_KEY)
            held_.set(event.code, event.value != 0);
        return {VhostUserQueueAction::complete, toBytes(event)};
    }

private:
    static constexpr std::size_t QueueLimit = 512;
    // The touchscreen's absolute range is fixed, as in the VNC touchscreen
    // and upstream's Android product: the guest reads the limits at probe
    // time and keeps them across every later display mode.
    static constexpr std::int32_t AbsoluteMaximum = 32767;
    static constexpr std::int32_t ContactSlotMaximum = 9;
    static constexpr std::int32_t TrackingIdMaximum = 65535;
    static constexpr std::int32_t ToolTypeFinger = 0;
    static constexpr std::int32_t ToolTypePalm = 2;

    static void setBit(virtio_input_config &config, std::uint16_t code)
    {
        config.u.bitmap[code / 8] |= 1u << (code % 8);
        config.size = std::max(config.size, static_cast<std::uint8_t>(code / 8 + 1));
    }

    // Answers VIRTIO_INPUT_CFG_ABS_INFO for the touchscreen's axes, and
    // reports whether the subselect names one.
    bool absoluteInfo(virtio_input_config &config) const
    {
        std::uint32_t maximum = 0;
        switch (subselect_) {
        case ABS_X:
        case ABS_Y:
        case ABS_MT_POSITION_X:
        case ABS_MT_POSITION_Y:
            maximum = AbsoluteMaximum;
            break;
        case ABS_MT_SLOT:
            maximum = ContactSlotMaximum;
            break;
        case ABS_MT_TOOL_TYPE:
            maximum = ToolTypePalm;
            break;
        case ABS_MT_TRACKING_ID:
            maximum = TrackingIdMaximum;
            break;
        default:
            return false;
        }
        config.size = sizeof(config.u.abs);
        config.u.abs = {0, static_cast<__le32>(maximum), 0, 0, 0};
        return true;
    }

    std::int32_t pixel(int value, std::uint32_t extent) const
    {
        if (extent == 0)
            return 0;
        return std::clamp(value, 0, static_cast<int>(extent) - 1);
    }

    std::int32_t scaled(int value, std::uint32_t extent) const
    {
        if (extent <= 1)
            return 0;
        const auto clamped = static_cast<std::uint32_t>(
            std::clamp(value, 0, static_cast<int>(extent) - 1));
        return static_cast<std::int32_t>(
            static_cast<std::uint64_t>(clamped) * AbsoluteMaximum / (extent - 1));
    }

    // One contact in slot 0, reported with protocol B and the legacy ABS_X/Y
    // pair. Android's InputReader creates a touch mapper for a device with
    // BTN_TOUCH and the multi-touch axes, and touches the display through it.
    void appendTouchPosition()
    {
        append(EV_ABS, ABS_MT_POSITION_X, scaled(touchPixelX_, width_));
        append(EV_ABS, ABS_MT_POSITION_Y, scaled(touchPixelY_, height_));
        append(EV_ABS, ABS_X, scaled(touchPixelX_, width_));
        append(EV_ABS, ABS_Y, scaled(touchPixelY_, height_));
    }

    void touchPress()
    {
        if (touchDown_)
            return;
        touchDown_ = true;
        trackingId_ = trackingId_ < 0 || trackingId_ == TrackingIdMaximum ? 0 : trackingId_ + 1;
        // BTN_TOUCH leads the report for Linux's legacy emulation, and the
        // tool type precedes the new tracking ID: a slot that last held a
        // palm still carries that tool type until it is overwritten.
        append(EV_KEY, BTN_TOUCH, 1);
        append(EV_ABS, ABS_MT_SLOT, 0);
        append(EV_ABS, ABS_MT_TOOL_TYPE, ToolTypeFinger);
        append(EV_ABS, ABS_MT_TRACKING_ID, trackingId_);
        appendTouchPosition();
    }

    void touchMove()
    {
        if (!touchDown_)
            return;
        append(EV_KEY, BTN_TOUCH, 1);
        append(EV_ABS, ABS_MT_SLOT, 0);
        appendTouchPosition();
    }

    void touchRelease()
    {
        if (!touchDown_)
            return;
        touchDown_ = false;
        append(EV_KEY, BTN_TOUCH, 0);
        append(EV_ABS, ABS_MT_SLOT, 0);
        append(EV_ABS, ABS_MT_TRACKING_ID, -1);
        append(EV_ABS, ABS_X, scaled(touchPixelX_, width_));
        append(EV_ABS, ABS_Y, scaled(touchPixelY_, height_));
        trackingId_ = -1;
    }

    // Android's key layout maps BACK, HOME (KEY_HOMEPAGE) and APP_SWITCH
    // above the legacy keyboard range; the virtual keyboard advertises them
    // with the rest of its keys.
    static constexpr std::int32_t KeyAppSwitch = 0x244;

    bool acceptsKey(std::int32_t code) const
    {
        // A button panel must not present an alphabetic keyboard to a guest.
        if (systemKeys_) {
            return code == KEY_POWER || code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN ||
                code == KEY_BACK || code == KEY_HOMEPAGE;
        }
        return keyboard_ ? (code > KEY_RESERVED && code <= KEY_COMPOSE) ||
                code == KEY_BACK || code == KEY_HOMEPAGE || code == KeyAppSwitch :
            code >= BTN_LEFT && code <= BTN_EXTRA;
    }

    void append(std::uint16_t type, std::uint16_t code, std::int32_t value)
    {
        pending_.push_back({type, code, static_cast<std::uint32_t>(value)});
    }

    void release()
    {
        pending_.clear();
        if (touchscreen_) {
            touchRelease();
            if (!pending_.empty())
                append(EV_SYN, SYN_REPORT, 0);
            held_.reset();
            return;
        }
        for (std::uint16_t code = 0; code < held_.size(); ++code) {
            if (held_[code])
                append(EV_KEY, code, 0);
        }
        append(EV_SYN, SYN_REPORT, 0);
    }

    void enqueue(InputReport input)
    {
        if (input.action == InputAction::ReleaseAll) {
            release();
            return;
        }
        // A press report carries eight events before its SYN.
        if (pending_.size() + 12 > QueueLimit)
            release();
        const auto before = pending_.size();
        switch (input.action) {
        case InputAction::Key:
        case InputAction::Button:
            if ((input.action == InputAction::Key) == keyboard_ && acceptsKey(input.first) &&
                input.second >= 0 && input.second <= (keyboard_ ? 2 : 1))
                append(EV_KEY, input.first, input.second);
            break;
        case InputAction::TouchButton:
            if (touchscreen_) {
                if (input.second)
                    touchPress();
                else
                    touchRelease();
            } else if (touch_ && acceptsKey(input.first) && input.second >= 0 && input.second <= 1) {
                append(EV_KEY, input.first, input.second);
            }
            break;
        case InputAction::Motion:
        case InputAction::Wheel:
            if (!keyboard_ && !touch_ && !touchscreen_) {
                const bool wheel = input.action == InputAction::Wheel;
                if (input.first)
                    append(EV_REL, wheel ? REL_HWHEEL : REL_X, input.first);
                if (input.second)
                    append(EV_REL, wheel ? REL_WHEEL : REL_Y, input.second);
            }
            break;
        case InputAction::MotionAbs:
            if (touchscreen_) {
                touchPixelX_ = pixel(input.first, width_);
                touchPixelY_ = pixel(input.second, height_);
                touchMove();
            } else if (touch_ && width_ > 0 && height_ > 0) {
                append(EV_ABS, ABS_X,
                    std::clamp(input.first, 0, static_cast<int>(width_) - 1));
                append(EV_ABS, ABS_Y,
                    std::clamp(input.second, 0, static_cast<int>(height_) - 1));
            }
            break;
        case InputAction::ReleaseAll:
            break;
        }
        if (pending_.size() > before)
            append(EV_SYN, SYN_REPORT, 0);
    }

    const bool keyboard_;
    const bool systemKeys_;
    const bool touch_;
    const bool touchscreen_;
    int source_;
    const std::uint32_t width_;
    const std::uint32_t height_;
    std::uint8_t select_{};
    std::uint8_t subselect_{};
    std::deque<virtio_input_event> pending_;
    std::bitset<KEY_MAX + 1> held_;
    bool touchDown_{};
    std::int32_t touchPixelX_{};
    std::int32_t touchPixelY_{};
    std::int32_t trackingId_{-1};
};
static_assert(sizeof(virtio_input_config) == 136);
static_assert(sizeof(virtio_input_event) == 8);

} // namespace

std::unique_ptr<VhostUserDevice> makeVirtioInput(InputDevice type, int source,
    std::uint32_t width, std::uint32_t height)
{
    return std::make_unique<VirtioInput>(type, source, width, height);
}

} // namespace uml::ohos
