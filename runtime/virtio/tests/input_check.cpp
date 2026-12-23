// SPDX-License-Identifier: GPL-2.0-or-later
#include "virtio/input.hpp"
#include "virtio/input_channel.hpp"
#include "vhost_user_device.hpp"

#include <linux/input-event-codes.h>
#include <linux/virtio_input.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdio>

using namespace uml::ohos;
using namespace uml::virtio;

static virtio_input_config select(VhostUserDevice &device, std::uint8_t select, std::uint8_t subselect)
{
    const std::array selection{select, subselect};
    device.writeConfiguration(0, 0, selection);
    const auto config = fromBytes<virtio_input_config>(device.configuration());
    assert(config.select == select && config.subsel == subselect);
    return config;
}

static bool advertised(const virtio_input_config &config, unsigned code)
{
    return code / 8 < config.size && (config.u.bitmap[code / 8] & (1u << (code % 8)));
}

static void report(int fd, InputAction action, int a, int b)
{
    const InputReport data{action, a, b};
    assert(send(fd, &data, sizeof(data), 0) == sizeof(data));
}

static void event(VhostUserDevice &device, int type, int code, int value)
{
    const auto reply = device.processQueue(0, 0, {}, sizeof(virtio_input_event));
    assert(reply.action == VhostUserQueueAction::complete && reply.response.size() == sizeof(virtio_input_event));
    const auto output = fromBytes<virtio_input_event>(reply.response);
    assert(output.type == type && output.code == code && static_cast<std::int32_t>(output.value) == value);
}

int main()
{
    int keys[2], pointer[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, keys) == 0);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pointer) == 0);
    auto keyboard = makeVirtioInput(InputDevice::Keyboard, keys[1]);
    auto mouse = makeVirtioInput(InputDevice::Mouse, pointer[1]);
    assert(keyboard->queueCount() == 2 && keyboard->eventDescriptor() == keys[1]);
    assert(mouse->queueCount() == 2 && mouse->eventDescriptor() == pointer[1]);

    const auto keyBits = select(*keyboard, VIRTIO_INPUT_CFG_EV_BITS, EV_KEY);
    assert(advertised(keyBits, KEY_A) && advertised(keyBits, KEY_RIGHTCTRL) && !advertised(keyBits, BTN_LEFT));
    // Android's navigation and volume keys arrive through the same virtual
    // keyboard; 0x244 is the key layout's APP_SWITCH.
    assert(advertised(keyBits, KEY_BACK) && advertised(keyBits, KEY_HOMEPAGE) &&
        advertised(keyBits, KEY_VOLUMEUP) && advertised(keyBits, KEY_VOLUMEDOWN) && advertised(keyBits, 0x244));
    assert(select(*keyboard, VIRTIO_INPUT_CFG_EV_BITS, EV_REL).size == 0);
    int systemKeyPair[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, systemKeyPair) == 0);
    auto systemKeys = makeVirtioInput(InputDevice::SystemKeys, systemKeyPair[1]);
    const auto systemKeyBits = select(*systemKeys, VIRTIO_INPUT_CFG_EV_BITS, EV_KEY);
    for (const auto code : {KEY_POWER, KEY_VOLUMEUP, KEY_VOLUMEDOWN, KEY_BACK, KEY_HOMEPAGE})
        assert(advertised(systemKeyBits, code));
    assert(!advertised(systemKeyBits, KEY_A) && !advertised(systemKeyBits, KEY_ENTER));
    report(systemKeyPair[0], InputAction::Key, KEY_A, 1);
    report(systemKeyPair[0], InputAction::Key, KEY_BACK, 1);
    report(systemKeyPair[0], InputAction::Key, KEY_BACK, 0);
    systemKeys->drainEventSource();
    event(*systemKeys, EV_KEY, KEY_BACK, 1);
    event(*systemKeys, EV_SYN, SYN_REPORT, 0);
    event(*systemKeys, EV_KEY, KEY_BACK, 0);
    event(*systemKeys, EV_SYN, SYN_REPORT, 0);
    close(systemKeyPair[0]);
    close(systemKeyPair[1]);

    const auto mouseKeys = select(*mouse, VIRTIO_INPUT_CFG_EV_BITS, EV_KEY);
    assert(!advertised(mouseKeys, KEY_A) && advertised(mouseKeys, BTN_LEFT) && advertised(mouseKeys, BTN_MIDDLE));
    const auto axes = select(*mouse, VIRTIO_INPUT_CFG_EV_BITS, EV_REL);
    assert(advertised(axes, REL_X) && advertised(axes, REL_Y) && advertised(axes, REL_WHEEL) &&
        advertised(axes, REL_HWHEEL));
    const auto ids = select(*mouse, VIRTIO_INPUT_CFG_ID_DEVIDS, 0);
    assert(ids.u.ids.bustype == 6 && ids.size == sizeof(ids.u.ids));

    assert(keyboard->processQueue(0, 0, {}, 8).action == VhostUserQueueAction::retry);
    report(keys[0], InputAction::Button, BTN_LEFT, 1);
    report(keys[0], InputAction::Key, KEY_LEFTCTRL, 1);
    report(keys[0], InputAction::Key, KEY_A, 1);
    report(keys[0], InputAction::Key, KEY_A, 2);
    report(keys[0], InputAction::Key, KEY_A, 0);
    keyboard->drainEventSource();
    assert(keyboard->processQueue(0, 0, {}, 3).response.empty());
    event(*keyboard, EV_KEY, KEY_LEFTCTRL, 1);
    event(*keyboard, EV_SYN, SYN_REPORT, 0);
    for (const int value : {1, 2, 0}) {
        event(*keyboard, EV_KEY, KEY_A, value);
        event(*keyboard, EV_SYN, SYN_REPORT, 0);
    }
    report(keys[0], InputAction::ReleaseAll, 0, 0);
    keyboard->drainEventSource();
    event(*keyboard, EV_KEY, KEY_LEFTCTRL, 0);
    event(*keyboard, EV_SYN, SYN_REPORT, 0);
    assert(keyboard->processQueue(0, 0, {}, 8).action == VhostUserQueueAction::retry);
    assert(keyboard->processQueue(1, 0, {}, 0).action == VhostUserQueueAction::complete);

    report(pointer[0], InputAction::Motion, -2, 7);
    report(pointer[0], InputAction::Wheel, 0, -1);
    report(pointer[0], InputAction::Button, BTN_RIGHT, 1);
    mouse->drainEventSource();
    event(*mouse, EV_REL, REL_X, -2);
    event(*mouse, EV_REL, REL_Y, 7);
    event(*mouse, EV_SYN, SYN_REPORT, 0);
    event(*mouse, EV_REL, REL_WHEEL, -1);
    event(*mouse, EV_SYN, SYN_REPORT, 0);
    event(*mouse, EV_KEY, BTN_RIGHT, 1);
    event(*mouse, EV_SYN, SYN_REPORT, 0);

    // Absolute touch pointer: no relative axes, EV_ABS X/Y bounded by the
    // boot scanout extent, and the pointer property that makes libinput/Weston
    // move the cursor before dispatching the button.
    int touch[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, touch) == 0);
    auto touchDevice = makeVirtioInput(InputDevice::Touch, touch[1], 2800, 1840);
    assert(touchDevice->eventDescriptor() == touch[1]);
    const auto touchKeys = select(*touchDevice, VIRTIO_INPUT_CFG_EV_BITS, EV_KEY);
    assert(advertised(touchKeys, BTN_LEFT) && advertised(touchKeys, BTN_RIGHT) &&
        !advertised(touchKeys, KEY_A));
    assert(select(*touchDevice, VIRTIO_INPUT_CFG_EV_BITS, EV_REL).size == 0);
    const auto touchAxes = select(*touchDevice, VIRTIO_INPUT_CFG_EV_BITS, EV_ABS);
    assert(advertised(touchAxes, ABS_X) && advertised(touchAxes, ABS_Y));
    const auto properties = select(*touchDevice, VIRTIO_INPUT_CFG_PROP_BITS, 0);
    assert(advertised(properties, INPUT_PROP_POINTER));
    const auto xInfo = select(*touchDevice, VIRTIO_INPUT_CFG_ABS_INFO, ABS_X);
    const auto yInfo = select(*touchDevice, VIRTIO_INPUT_CFG_ABS_INFO, ABS_Y);
    assert(xInfo.size == sizeof(xInfo.u.abs) && xInfo.u.abs.min == 0 && xInfo.u.abs.max == 2799);
    assert(yInfo.u.abs.min == 0 && yInfo.u.abs.max == 1839);
    report(touch[0], InputAction::MotionAbs, 3000, -5);
    touchDevice->drainEventSource();
    event(*touchDevice, EV_ABS, ABS_X, 2799);
    event(*touchDevice, EV_ABS, ABS_Y, 0);
    event(*touchDevice, EV_SYN, SYN_REPORT, 0);
    report(touch[0], InputAction::TouchButton, BTN_LEFT, 1);
    touchDevice->drainEventSource();
    event(*touchDevice, EV_KEY, BTN_LEFT, 1);
    event(*touchDevice, EV_SYN, SYN_REPORT, 0);

    // Direct touchscreen for Android: the bits EventHub classifies as TOUCH
    // and TOUCH_MT, the fixed 0..32767 range, and one protocol-B contact.
    int panel[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, panel) == 0);
    auto touchPanel = makeVirtioInput(InputDevice::Touchscreen, panel[1], 2800, 1840);
    const auto panelKeys = select(*touchPanel, VIRTIO_INPUT_CFG_EV_BITS, EV_KEY);
    assert(advertised(panelKeys, BTN_TOUCH) && !advertised(panelKeys, BTN_LEFT));
    assert(select(*touchPanel, VIRTIO_INPUT_CFG_EV_BITS, EV_REL).size == 0);
    const auto panelAxes = select(*touchPanel, VIRTIO_INPUT_CFG_EV_BITS, EV_ABS);
    assert(advertised(panelAxes, ABS_X) && advertised(panelAxes, ABS_Y) &&
        advertised(panelAxes, ABS_MT_SLOT) && advertised(panelAxes, ABS_MT_POSITION_X) &&
        advertised(panelAxes, ABS_MT_POSITION_Y) && advertised(panelAxes, ABS_MT_TOOL_TYPE) &&
        advertised(panelAxes, ABS_MT_TRACKING_ID));
    const auto panelProperties = select(*touchPanel, VIRTIO_INPUT_CFG_PROP_BITS, 0);
    assert(advertised(panelProperties, INPUT_PROP_DIRECT) &&
        !advertised(panelProperties, INPUT_PROP_POINTER));
    const auto panelX = select(*touchPanel, VIRTIO_INPUT_CFG_ABS_INFO, ABS_X);
    const auto panelY = select(*touchPanel, VIRTIO_INPUT_CFG_ABS_INFO, ABS_MT_POSITION_Y);
    const auto panelSlot = select(*touchPanel, VIRTIO_INPUT_CFG_ABS_INFO, ABS_MT_SLOT);
    const auto panelTool = select(*touchPanel, VIRTIO_INPUT_CFG_ABS_INFO, ABS_MT_TOOL_TYPE);
    const auto panelId = select(*touchPanel, VIRTIO_INPUT_CFG_ABS_INFO, ABS_MT_TRACKING_ID);
    assert(panelX.u.abs.max == 32767 && panelY.u.abs.max == 32767);
    assert(panelSlot.u.abs.max == 9 && panelTool.u.abs.max == 2 && panelId.u.abs.max == 65535);
    // A position before the press only seeds the first contact.
    report(panel[0], InputAction::MotionAbs, 3000, -5);
    touchPanel->drainEventSource();
    assert(touchPanel->processQueue(0, 0, {}, sizeof(virtio_input_event)).action ==
        VhostUserQueueAction::retry);
    report(panel[0], InputAction::TouchButton, BTN_LEFT, 1);
    touchPanel->drainEventSource();
    event(*touchPanel, EV_KEY, BTN_TOUCH, 1);
    event(*touchPanel, EV_ABS, ABS_MT_SLOT, 0);
    event(*touchPanel, EV_ABS, ABS_MT_TOOL_TYPE, 0);
    event(*touchPanel, EV_ABS, ABS_MT_TRACKING_ID, 0);
    event(*touchPanel, EV_ABS, ABS_MT_POSITION_X, 32767);
    event(*touchPanel, EV_ABS, ABS_MT_POSITION_Y, 0);
    event(*touchPanel, EV_ABS, ABS_X, 32767);
    event(*touchPanel, EV_ABS, ABS_Y, 0);
    event(*touchPanel, EV_SYN, SYN_REPORT, 0);
    report(panel[0], InputAction::MotionAbs, 0, 1839);
    touchPanel->drainEventSource();
    event(*touchPanel, EV_KEY, BTN_TOUCH, 1);
    event(*touchPanel, EV_ABS, ABS_MT_SLOT, 0);
    event(*touchPanel, EV_ABS, ABS_MT_POSITION_X, 0);
    event(*touchPanel, EV_ABS, ABS_MT_POSITION_Y, 32767);
    event(*touchPanel, EV_ABS, ABS_X, 0);
    event(*touchPanel, EV_ABS, ABS_Y, 32767);
    event(*touchPanel, EV_SYN, SYN_REPORT, 0);
    report(panel[0], InputAction::TouchButton, BTN_LEFT, 0);
    touchPanel->drainEventSource();
    event(*touchPanel, EV_KEY, BTN_TOUCH, 0);
    event(*touchPanel, EV_ABS, ABS_MT_SLOT, 0);
    event(*touchPanel, EV_ABS, ABS_MT_TRACKING_ID, -1);
    event(*touchPanel, EV_ABS, ABS_X, 0);
    event(*touchPanel, EV_ABS, ABS_Y, 32767);
    event(*touchPanel, EV_SYN, SYN_REPORT, 0);

    // Queue saturation must release a button already delivered to the guest.
    for (int burst = 0; burst < 3; ++burst) {
        for (int i = 0; i < 64; ++i)
            report(pointer[0], InputAction::Motion, 1, 1);
        mouse->drainEventSource();
    }
    event(*mouse, EV_KEY, BTN_RIGHT, 0);
    event(*mouse, EV_SYN, SYN_REPORT, 0);
    mouse->reset();
    assert(mouse->processQueue(0, 0, {}, 8).action == VhostUserQueueAction::retry);

    report(pointer[0], InputAction::Button, BTN_LEFT, 1);
    mouse->drainEventSource();
    event(*mouse, EV_KEY, BTN_LEFT, 1);
    event(*mouse, EV_SYN, SYN_REPORT, 0);
    close(pointer[0]);
    mouse->drainEventSource();
    assert(mouse->eventDescriptor() == -1);
    event(*mouse, EV_KEY, BTN_LEFT, 0);
    event(*mouse, EV_SYN, SYN_REPORT, 0);

    close(pointer[1]);
    close(keys[0]);
    close(keys[1]);
    close(touch[0]);
    close(touch[1]);
    close(panel[0]);
    close(panel[1]);
    std::puts("VIRTIO_INPUT_HOST_CHECK=pass");
}
