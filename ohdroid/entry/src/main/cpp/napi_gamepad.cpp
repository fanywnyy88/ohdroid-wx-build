// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's gamepad relay listens on vsock 5558 and turns the host's game
// controllers into uhid devices, in the AGP1 frames Andarium documents for
// the same relay. The host's controllers come from the OHOS Game Controller
// Kit: its device monitor names each controller and its button and axis
// monitors carry the state. The bridge synthesizes one standard gamepad HID
// descriptor per controller and streams its reports to the relay; the guest
// relay knows no controller family, so the identity and the report layout
// belong here.
//
// The kit reports normalized stick and trigger values; raw device units are
// scaled as well because the C API does not state the range on every device.

#include <napi/native_api.h>

#include "gamepad/agp1.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <hilog/log.h>
#include <mutex>
#include <new>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <GameControllerKit/game_device.h>
#include <GameControllerKit/game_pad.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x4000
#endif

namespace {

constexpr std::size_t SlotCount = uml::gamepad::slotCount;
constexpr std::size_t ReportSize = 13;

/* One gamepad: four axes, a hat and sixteen buttons. X/Y are the left stick,
 * Z/Rz the triggers (0 through 255), Rx/Ry the right stick. The button
 * numbers follow the kernel's gamepad usage table: A B C X Y Z LB RB LT RT
 * Select Start Mode L3 R3. */
constexpr std::uint8_t ReportDescriptor[] = {
    0x05, 0x01, 0x09, 0x05, 0xa1, 0x01,
    0x09, 0x30, 0x09, 0x31, 0x16, 0x00, 0x80, 0x26, 0xff, 0x7f,
    0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
    0x09, 0x32, 0x09, 0x35, 0x15, 0x00, 0x25, 0xff,
    0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
    0x09, 0x33, 0x09, 0x36, 0x16, 0x00, 0x80, 0x26, 0xff, 0x7f,
    0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
    0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3b, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x03,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x10, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x10, 0x81, 0x02,
    0xc0,
};

napi_threadsafe_function callback = nullptr;
std::thread worker;
std::atomic<bool> running {false};
bool kitRegistered = false;
std::mutex stateLock;
std::mutex sendLock;
int streamFd = -1;

struct Slot {
    bool used {};
    bool created {};
    std::string deviceId;
    std::string name;
    std::uint32_t product {};
    std::uint32_t version {};
    std::array<std::uint8_t, ReportSize> report {};
    std::uint64_t reportsSent {};
    std::uint64_t reportsDropped {};
};

std::array<Slot, SlotCount> slots;

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------

int ConnectGuest()
{
    void *library = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!library)
        return -ENOTCONN;
    using ConnectVsock = int (*)(std::uint32_t, std::uint32_t);
    const auto connect = reinterpret_cast<ConnectVsock>(dlsym(library, "UmlWorkerConnectVsock"));
    const int fd = connect ? connect(uml::gamepad::port, 1000) : -ENOTSUP;
    dlclose(library);
    return fd;
}

bool WriteFrame(const std::vector<std::uint8_t> &frame)
{
    if (frame.empty())
        return false;
    const std::lock_guard lock(sendLock);
    if (streamFd < 0)
        return false;
    for (std::size_t sent = 0; sent < frame.size();) {
        const ssize_t count = send(streamFd, frame.data() + sent, frame.size() - sent,
            MSG_DONTWAIT | MSG_NOSIGNAL);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (count == 0)
            return false;
        sent += static_cast<std::size_t>(count);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

std::uint16_t Load16(const std::uint8_t *bytes)
{
    return static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8U));
}

std::uint32_t Load32(const std::uint8_t *bytes)
{
    return static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

std::string Hex(const std::uint8_t *bytes, std::size_t size)
{
    static const char digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(size * 2);
    for (std::size_t index = 0; index < size; ++index) {
        text.push_back(digits[bytes[index] >> 4U]);
        text.push_back(digits[bytes[index] & 0x0fU]);
    }
    return text;
}

void Publish(const std::string &json)
{
    auto *text = new (std::nothrow) std::string(json);
    if (text == nullptr)
        return;
    // Stop clears the callback under the same lock before it releases the
    // function, so a kit thread never calls a released function.
    const std::lock_guard lock(stateLock);
    if (!running.load() || callback == nullptr ||
        napi_call_threadsafe_function(callback, text, napi_tsfn_nonblocking) != napi_ok)
        delete text;
}

void SendCreate(std::size_t index)
{
    uml::gamepad::Identity identity {};
    {
        const std::lock_guard lock(stateLock);
        const Slot &slot = slots[index];
        if (!slot.used)
            return;
        identity.bus = 0x03;  // USB
        identity.product = slot.product;
        identity.version = slot.version;
        identity.name = slot.name;
        identity.uniq = slot.deviceId;
    }
    const auto frame = uml::gamepad::encodeCreate(static_cast<std::uint8_t>(index), identity,
        ReportDescriptor, sizeof(ReportDescriptor));
    if (WriteFrame(frame)) {
        const std::lock_guard lock(stateLock);
        if (slots[index].used)
            slots[index].created = true;
    }
}

void SendDestroy(std::size_t index)
{
    (void)WriteFrame(uml::gamepad::encodeDestroy(static_cast<std::uint8_t>(index)));
    const std::lock_guard lock(stateLock);
    slots[index].created = false;
}

void SendInput(std::size_t index)
{
    std::array<std::uint8_t, ReportSize> report;
    {
        std::lock_guard lock(stateLock);
        Slot &slot = slots[index];
        if (!slot.used || !slot.created) {
            ++slot.reportsDropped;
            return;
        }
        report = slot.report;
        ++slot.reportsSent;
    }
    (void)WriteFrame(uml::gamepad::encodeInput(static_cast<std::uint8_t>(index), report.data(),
        report.size()));
}

// ---------------------------------------------------------------------------
// Slots and kit callbacks
// ---------------------------------------------------------------------------

std::size_t FindSlot(const char *deviceId)
{
    for (std::size_t index = 0; index < SlotCount; ++index)
        if (slots[index].used && slots[index].deviceId == deviceId)
            return index;
    return SlotCount;
}

template <std::size_t Button>
void SetButton(const GamePad_ButtonEvent *event)
{
    char *deviceId = nullptr;
    GamePad_Button_ActionType action {};
    if (OH_GamePad_ButtonEvent_GetDeviceId(event, &deviceId) != GAME_CONTROLLER_SUCCESS || deviceId == nullptr)
        return;
    const bool readable = OH_GamePad_ButtonEvent_GetButtonAction(event, &action) == GAME_CONTROLLER_SUCCESS;
    std::size_t index;
    {
        std::lock_guard lock(stateLock);
        index = FindSlot(deviceId);
        if (index < SlotCount && readable) {
            const std::size_t bit = Button - 1;
            std::uint8_t &byte = slots[index].report[11 + bit / 8];
            const std::uint8_t mask = static_cast<std::uint8_t>(1U << (bit % 8));
            if (action == GamePad_Button_ActionType::DOWN)
                byte = static_cast<std::uint8_t>(byte | mask);
            else
                byte = static_cast<std::uint8_t>(byte & ~mask);
        }
    }
    free(deviceId);
    if (index < SlotCount)
        SendInput(index);
}

double NormalizeStick(double value)
{
    if (std::fabs(value) <= 1.0)
        return std::clamp(value, -1.0, 1.0);
    return std::clamp(value / 32767.0, -1.0, 1.0);
}

double NormalizeTrigger(double value)
{
    if (value <= 1.0)
        return std::clamp(value, 0.0, 1.0);
    if (value <= 255.0)
        return value / 255.0;
    return std::clamp(value / 32767.0, 0.0, 1.0);
}

std::int16_t Axis16(double normalized)
{
    return static_cast<std::int16_t>(std::lround(std::clamp(normalized, -1.0, 1.0) * 32767.0));
}

std::uint8_t Axis8(double normalized)
{
    return static_cast<std::uint8_t>(std::lround(std::clamp(normalized, 0.0, 1.0) * 255.0));
}

template <int Axis>
void SetStick(const GamePad_AxisEvent *event)
{
    char *deviceId = nullptr;
    double first = 0;
    double second = 0;
    if (OH_GamePad_AxisEvent_GetDeviceId(event, &deviceId) != GAME_CONTROLLER_SUCCESS || deviceId == nullptr)
        return;
    if (Axis == 0) {
        OH_GamePad_AxisEvent_GetXAxisValue(event, &first);
        OH_GamePad_AxisEvent_GetYAxisValue(event, &second);
    } else if (Axis == 1) {
        OH_GamePad_AxisEvent_GetZAxisValue(event, &first);
        OH_GamePad_AxisEvent_GetRZAxisValue(event, &second);
    } else {
        OH_GamePad_AxisEvent_GetBrakeAxisValue(event, &first);
        OH_GamePad_AxisEvent_GetGasAxisValue(event, &second);
    }
    std::size_t index;
    {
        std::lock_guard lock(stateLock);
        index = FindSlot(deviceId);
        if (index < SlotCount) {
            std::uint8_t *report = slots[index].report.data();
            if (Axis == 0) {
                const auto x = Axis16(NormalizeStick(first));
                const auto y = Axis16(NormalizeStick(second));
                std::memcpy(report, &x, 2);
                std::memcpy(report + 2, &y, 2);
            } else if (Axis == 1) {
                const auto x = Axis16(NormalizeStick(first));
                const auto y = Axis16(NormalizeStick(second));
                std::memcpy(report + 6, &x, 2);
                std::memcpy(report + 8, &y, 2);
            } else {
                report[4] = Axis8(NormalizeTrigger(first));
                report[5] = Axis8(NormalizeTrigger(second));
            }
        }
    }
    free(deviceId);
    if (index < SlotCount)
        SendInput(index);
}

void SetHat(const GamePad_AxisEvent *event)
{
    char *deviceId = nullptr;
    double x = 0;
    double y = 0;
    if (OH_GamePad_AxisEvent_GetDeviceId(event, &deviceId) != GAME_CONTROLLER_SUCCESS || deviceId == nullptr)
        return;
    OH_GamePad_AxisEvent_GetHatXAxisValue(event, &x);
    OH_GamePad_AxisEvent_GetHatYAxisValue(event, &y);
    std::uint8_t hat = 0x0f;
    if (y < 0)
        hat = x < 0 ? 7 : (x > 0 ? 1 : 0);
    else if (y > 0)
        hat = x < 0 ? 5 : (x > 0 ? 3 : 4);
    else if (x < 0)
        hat = 6;
    else if (x > 0)
        hat = 2;
    std::size_t index;
    {
        std::lock_guard lock(stateLock);
        index = FindSlot(deviceId);
        if (index < SlotCount)
            slots[index].report[10] = hat;
    }
    free(deviceId);
    if (index < SlotCount)
        SendInput(index);
}

void OnDeviceEvent(const GameDevice_DeviceEvent *event)
{
    GameDevice_StatusChangedType change {};
    if (OH_GameDevice_DeviceEvent_GetChangedType(event, &change) != GAME_CONTROLLER_SUCCESS)
        return;
    GameDevice_DeviceInfo *info = nullptr;
    if (OH_GameDevice_DeviceEvent_GetDeviceInfo(event, &info) != GAME_CONTROLLER_SUCCESS || info == nullptr)
        return;
    char *deviceId = nullptr;
    char *name = nullptr;
    int32_t product = 0;
    int32_t version = 0;
    OH_GameDevice_DeviceInfo_GetDeviceId(info, &deviceId);
    OH_GameDevice_DeviceInfo_GetName(info, &name);
    OH_GameDevice_DeviceInfo_GetProduct(info, &product);
    OH_GameDevice_DeviceInfo_GetVersion(info, &version);
    OH_GameDevice_DestroyDeviceInfo(&info);
    const std::string id = deviceId != nullptr ? deviceId : "";
    const std::string label = name != nullptr ? name : "";
    free(deviceId);
    free(name);
    if (id.empty())
        return;

    if (change == GameDevice_StatusChangedType::ONLINE) {
        std::size_t index = SlotCount;
        std::string nameCopy;
        {
            std::lock_guard lock(stateLock);
            index = FindSlot(id.c_str());
            if (index < SlotCount)
                return;
            for (std::size_t candidate = 0; candidate < SlotCount; ++candidate) {
                if (!slots[candidate].used) {
                    index = candidate;
                    break;
                }
            }
            if (index == SlotCount)
                return;
            Slot &slot = slots[index];
            slot = Slot{};
            slot.used = true;
            slot.deviceId = id;
            slot.name = label.empty() ? "Game Controller" : label;
            slot.product = product > 0 ? static_cast<std::uint32_t>(product) : 0;
            slot.version = version > 0 ? static_cast<std::uint32_t>(version) : 0;
            slot.report[10] = 0x0f;
            nameCopy = slot.name;
        }
        SendCreate(index);
        char text[256];
        std::snprintf(text, sizeof(text),
            "{\"event\":\"device\",\"slot\":%zu,\"online\":true,\"name\":\"%s\"}", index, nameCopy.c_str());
        Publish(text);
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidGamepad", "controller online slot=%{public}zu name=%{public}s",
            index, nameCopy.c_str());
    } else {
        std::size_t index;
        {
            std::lock_guard lock(stateLock);
            index = FindSlot(id.c_str());
        }
        if (index == SlotCount)
            return;
        SendDestroy(index);
        char text[128];
        std::snprintf(text, sizeof(text), "{\"event\":\"device\",\"slot\":%zu,\"online\":false}", index);
        Publish(text);
        {
            std::lock_guard lock(stateLock);
            slots[index] = Slot{};
        }
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidGamepad", "controller offline slot=%{public}zu", index);
    }
}

// One trampoline per physical control: the kit passes no context.
#define OHDROID_BUTTON_TRAMPOLINE(name, number) \
    void On##name(const GamePad_ButtonEvent *event) { SetButton<number>(event); }

OHDROID_BUTTON_TRAMPOLINE(ButtonA, 1)
OHDROID_BUTTON_TRAMPOLINE(ButtonB, 2)
OHDROID_BUTTON_TRAMPOLINE(ButtonC, 3)
OHDROID_BUTTON_TRAMPOLINE(ButtonX, 4)
OHDROID_BUTTON_TRAMPOLINE(ButtonY, 5)
OHDROID_BUTTON_TRAMPOLINE(LeftShoulder, 7)
OHDROID_BUTTON_TRAMPOLINE(RightShoulder, 8)
OHDROID_BUTTON_TRAMPOLINE(LeftTrigger, 9)
OHDROID_BUTTON_TRAMPOLINE(RightTrigger, 10)
OHDROID_BUTTON_TRAMPOLINE(Menu, 12)
OHDROID_BUTTON_TRAMPOLINE(Home, 13)
OHDROID_BUTTON_TRAMPOLINE(LeftThumbstick, 14)
OHDROID_BUTTON_TRAMPOLINE(RightThumbstick, 15)

void OnLeftStick(const GamePad_AxisEvent *event) { SetStick<0>(event); }
void OnRightStick(const GamePad_AxisEvent *event) { SetStick<1>(event); }
void OnTriggers(const GamePad_AxisEvent *event) { SetStick<2>(event); }
void OnDpad(const GamePad_AxisEvent *event) { SetHat(event); }

bool RegisterKit()
{
    bool all = true;
    all &= OH_GameDevice_RegisterDeviceMonitor(OnDeviceEvent) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_ButtonA_RegisterButtonInputMonitor(OnButtonA) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_ButtonB_RegisterButtonInputMonitor(OnButtonB) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_ButtonC_RegisterButtonInputMonitor(OnButtonC) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_ButtonX_RegisterButtonInputMonitor(OnButtonX) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_ButtonY_RegisterButtonInputMonitor(OnButtonY) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_LeftShoulder_RegisterButtonInputMonitor(OnLeftShoulder) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_RightShoulder_RegisterButtonInputMonitor(OnRightShoulder) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_LeftTrigger_RegisterButtonInputMonitor(OnLeftTrigger) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_RightTrigger_RegisterButtonInputMonitor(OnRightTrigger) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_ButtonMenu_RegisterButtonInputMonitor(OnMenu) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_ButtonHome_RegisterButtonInputMonitor(OnHome) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_LeftThumbstick_RegisterButtonInputMonitor(OnLeftThumbstick) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_RightThumbstick_RegisterButtonInputMonitor(OnRightThumbstick) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_LeftTrigger_RegisterAxisInputMonitor(OnTriggers) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_RightTrigger_RegisterAxisInputMonitor(OnTriggers) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_LeftThumbstick_RegisterAxisInputMonitor(OnLeftStick) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_RightThumbstick_RegisterAxisInputMonitor(OnRightStick) == GAME_CONTROLLER_SUCCESS;
    all &= OH_GamePad_Dpad_RegisterAxisInputMonitor(OnDpad) == GAME_CONTROLLER_SUCCESS;
    return all;
}

void UnregisterKit()
{
    (void)OH_GameDevice_UnregisterDeviceMonitor();
    (void)OH_GamePad_ButtonA_UnregisterButtonInputMonitor();
    (void)OH_GamePad_ButtonB_UnregisterButtonInputMonitor();
    (void)OH_GamePad_ButtonC_UnregisterButtonInputMonitor();
    (void)OH_GamePad_ButtonX_UnregisterButtonInputMonitor();
    (void)OH_GamePad_ButtonY_UnregisterButtonInputMonitor();
    (void)OH_GamePad_LeftShoulder_UnregisterButtonInputMonitor();
    (void)OH_GamePad_RightShoulder_UnregisterButtonInputMonitor();
    (void)OH_GamePad_LeftTrigger_UnregisterButtonInputMonitor();
    (void)OH_GamePad_RightTrigger_UnregisterButtonInputMonitor();
    (void)OH_GamePad_ButtonMenu_UnregisterButtonInputMonitor();
    (void)OH_GamePad_ButtonHome_UnregisterButtonInputMonitor();
    (void)OH_GamePad_LeftThumbstick_UnregisterButtonInputMonitor();
    (void)OH_GamePad_RightThumbstick_UnregisterButtonInputMonitor();
    (void)OH_GamePad_LeftTrigger_UnregisterAxisInputMonitor();
    (void)OH_GamePad_RightTrigger_UnregisterAxisInputMonitor();
    (void)OH_GamePad_LeftThumbstick_UnregisterAxisInputMonitor();
    (void)OH_GamePad_RightThumbstick_UnregisterAxisInputMonitor();
    (void)OH_GamePad_Dpad_UnregisterAxisInputMonitor();
}

// The controllers the kit already knows when the bridge starts.
void EnumerateDevices()
{
    GameDevice_AllDeviceInfos *all = nullptr;
    if (OH_GameDevice_GetAllDeviceInfos(&all) != GAME_CONTROLLER_SUCCESS || all == nullptr)
        return;
    int32_t count = 0;
    OH_GameDevice_AllDeviceInfos_GetCount(all, &count);
    for (int32_t index = 0; index < count; ++index) {
        GameDevice_DeviceInfo *info = nullptr;
        if (OH_GameDevice_AllDeviceInfos_GetDeviceInfo(all, index, &info) != GAME_CONTROLLER_SUCCESS ||
            info == nullptr)
            continue;
        char *deviceId = nullptr;
        char *name = nullptr;
        int32_t product = 0;
        int32_t version = 0;
        OH_GameDevice_DeviceInfo_GetDeviceId(info, &deviceId);
        OH_GameDevice_DeviceInfo_GetName(info, &name);
        OH_GameDevice_DeviceInfo_GetProduct(info, &product);
        OH_GameDevice_DeviceInfo_GetVersion(info, &version);
        OH_GameDevice_DestroyDeviceInfo(&info);
        const std::string id = deviceId != nullptr ? deviceId : "";
        const std::string label = name != nullptr ? name : "";
        free(deviceId);
        free(name);
        if (id.empty())
            continue;
        std::size_t slot = SlotCount;
        {
            std::lock_guard lock(stateLock);
            slot = FindSlot(id.c_str());
            if (slot < SlotCount)
                continue;
            for (std::size_t candidate = 0; candidate < SlotCount; ++candidate) {
                if (!slots[candidate].used) {
                    slot = candidate;
                    break;
                }
            }
            if (slot == SlotCount)
                continue;
            Slot &entry = slots[slot];
            entry = Slot{};
            entry.used = true;
            entry.deviceId = id;
            entry.name = label.empty() ? "Game Controller" : label;
            entry.product = product > 0 ? static_cast<std::uint32_t>(product) : 0;
            entry.version = version > 0 ? static_cast<std::uint32_t>(version) : 0;
            entry.report[10] = 0x0f;
        }
        SendCreate(slot);
    }
    OH_GameDevice_DestroyAllDeviceInfos(&all);
}

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------

bool ReadExact(int fd, std::uint8_t *data, std::size_t size, int timeoutMs, bool &timedOut)
{
    timedOut = false;
    std::size_t done = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (done < size) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            timedOut = true;
            return false;
        }
        pollfd entry {fd, POLLIN, 0};
        const int ready = poll(&entry, 1, static_cast<int>(left));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0)
            return false;
        if (ready == 0) {
            timedOut = true;
            return false;
        }
        const ssize_t count = recv(fd, data + done, size - done, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        done += static_cast<std::size_t>(count);
    }
    return true;
}

void HandleFrame(uml::gamepad::Frame type, const std::vector<std::uint8_t> &payload)
{
    switch (type) {
    case uml::gamepad::Frame::created: {
        if (payload.size() < 8)
            return;
        const std::size_t slot = payload[0];
        const std::int32_t result = static_cast<std::int32_t>(Load32(payload.data() + 4));
        if (slot >= SlotCount)
            return;
        {
            std::lock_guard lock(stateLock);
            slots[slot].created = result == 0;
        }
        char text[96];
        std::snprintf(text, sizeof(text), "{\"event\":\"created\",\"slot\":%zu,\"result\":%d}", slot, result);
        Publish(text);
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidGamepad", "guest created slot=%{public}zu result=%{public}d",
            slot, result);
        return;
    }
    case uml::gamepad::Frame::event: {
        if (payload.size() < 4)
            return;
        char text[96];
        std::snprintf(text, sizeof(text), "{\"event\":\"uhid\",\"slot\":%u,\"kind\":%u}", payload[0], payload[1]);
        Publish(text);
        return;
    }
    case uml::gamepad::Frame::output: {
        if (payload.size() < 4)
            return;
        const std::size_t size = Load16(payload.data() + 2);
        if (4 + size > payload.size())
            return;
        char text[192];
        std::snprintf(text, sizeof(text),
            "{\"event\":\"output\",\"slot\":%u,\"type\":%u,\"data\":\"%s\"}", payload[0], payload[1],
            Hex(payload.data() + 4, size).c_str());
        Publish(text);
        return;
    }
    case uml::gamepad::Frame::getReport: {
        // The descriptor has no report IDs beyond the input reports; answer
        // "not found" as the relay expects an error number here.
        if (payload.size() < 8)
            return;
        std::vector<std::uint8_t> reply(10);
        reply[0] = payload[0];
        reply[2] = 2;  // ENOENT
        reply[3] = 0;
        std::memcpy(reply.data() + 4, payload.data() + 4, 4);
        (void)WriteFrame(uml::gamepad::encodeFrame(uml::gamepad::Frame::getReportReply,
            reply.data(), reply.size()));
        return;
    }
    case uml::gamepad::Frame::setReport: {
        if (payload.size() < 8)
            return;
        std::vector<std::uint8_t> reply(8);
        reply[0] = payload[0];
        std::memcpy(reply.data() + 4, payload.data() + 4, 4);
        (void)WriteFrame(uml::gamepad::encodeFrame(uml::gamepad::Frame::setReportReply,
            reply.data(), reply.size()));
        return;
    }
    default:
        return;
    }
}

void ReadLoop(int fd)
{
    std::vector<std::uint8_t> buffer;
    std::array<std::uint8_t, 2048> chunk {};
    while (running.load()) {
        pollfd entry {fd, POLLIN, 0};
        const int ready = poll(&entry, 1, 500);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0)
            return;
        if (ready == 0)
            continue;
        const ssize_t count = recv(fd, chunk.data(), chunk.size(), 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return;
        buffer.insert(buffer.end(), chunk.begin(), chunk.begin() + count);
        for (;;) {
            if (buffer.size() < uml::gamepad::headerSize)
                break;
            uml::gamepad::Frame type {};
            std::uint16_t size = 0;
            if (!uml::gamepad::decodeHeader(buffer.data(), buffer.size(), type, size))
                return;
            if (buffer.size() < uml::gamepad::headerSize + size)
                break;
            const std::vector<std::uint8_t> payload(buffer.begin() + uml::gamepad::headerSize,
                buffer.begin() + uml::gamepad::headerSize + size);
            buffer.erase(buffer.begin(), buffer.begin() + uml::gamepad::headerSize + size);
            HandleFrame(type, payload);
        }
    }
}

bool ReadHello(int fd)
{
    std::uint8_t header[uml::gamepad::headerSize];
    bool timedOut = false;
    if (!ReadExact(fd, header, sizeof(header), 2000, timedOut))
        return false;
    uml::gamepad::Frame type {};
    std::uint16_t size = 0;
    if (!uml::gamepad::decodeHeader(header, sizeof(header), type, size) ||
        type != uml::gamepad::Frame::hello)
        return false;
    if (size < 4 || size > uml::gamepad::maximumPayload)
        return false;
    std::vector<std::uint8_t> payload(size);
    if (!ReadExact(fd, payload.data(), payload.size(), 1000, timedOut))
        return false;
    const std::uint16_t version = Load16(payload.data());
    const std::uint8_t slotCount = payload[2];
    if (version != uml::gamepad::protocolVersion || slotCount < uml::gamepad::slotCount)
        return false;
    return true;
}

void RunGamepad()
{
    while (running.load()) {
        const int fd = ConnectGuest();
        if (fd < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        bool hello = false;
        for (int attempt = 0; attempt < 3 && running.load(); ++attempt) {
            if (ReadHello(fd)) {
                hello = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!hello) {
            close(fd);
            if (running.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        {
            const std::lock_guard lock(stateLock);
            if (!running.load()) {
                close(fd);
                break;
            }
            streamFd = fd;
            for (auto &slot : slots)
                slot.created = false;
        }
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidGamepad", "connected port=%{public}u fd=%{public}d",
            uml::gamepad::port, fd);
        std::vector<std::size_t> pending;
        {
            const std::lock_guard lock(stateLock);
            for (std::size_t index = 0; index < SlotCount; ++index)
                if (slots[index].used)
                    pending.push_back(index);
        }
        for (const auto index : pending)
            SendCreate(index);
        ReadLoop(fd);
        {
            const std::lock_guard lock(stateLock);
            if (streamFd == fd)
                streamFd = -1;
            for (auto &slot : slots)
                slot.created = false;
        }
        close(fd);
        if (running.load()) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidGamepad", "disconnected");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
}

void StopService()
{
    napi_threadsafe_function released = nullptr;
    {
        const std::lock_guard lock(stateLock);
        if (!running.exchange(false))
            return;
        released = callback;
        callback = nullptr;
        if (streamFd >= 0)
            shutdown(streamFd, SHUT_RDWR);
    }
    if (kitRegistered) {
        UnregisterKit();
        kitRegistered = false;
    }
    if (worker.joinable())
        worker.join();
    if (released != nullptr)
        napi_release_threadsafe_function(released, napi_tsfn_release);
    {
        const std::lock_guard lock(stateLock);
        for (auto &slot : slots)
            slot = Slot{};
        streamFd = -1;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidGamepad", "stopped");
}

napi_value Start(napi_env env, napi_callback_info info)
{
    std::size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1)
        return nullptr;
    if (running.load())
        return nullptr;
    napi_value name {};
    napi_create_string_utf8(env, "ohdroid.gamepad", NAPI_AUTO_LENGTH, &name);
    napi_threadsafe_function created = nullptr;
    if (napi_create_threadsafe_function(env, argv[0], nullptr, name, 0, 1, nullptr, nullptr, nullptr,
            [](napi_env env, napi_value jsCallback, void *, void *data) {
                auto *text = static_cast<std::string *>(data);
                if (env != nullptr && jsCallback != nullptr) {
                    napi_value argument {};
                    if (napi_create_string_utf8(env, text->c_str(), text->size(), &argument) == napi_ok) {
                        napi_value undefined {};
                        napi_get_undefined(env, &undefined);
                        napi_call_function(env, undefined, jsCallback, 1, &argument, nullptr);
                    }
                }
                delete text;
            },
            &created) != napi_ok)
        return nullptr;
    {
        const std::lock_guard lock(stateLock);
        callback = created;
        running = true;
    }
    kitRegistered = RegisterKit();
    if (!kitRegistered)
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, "OhdroidGamepad", "the game controller kit is unavailable");
    EnumerateDevices();
    try {
        worker = std::thread(RunGamepad);
    } catch (...) {
        StopService();
        return nullptr;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidGamepad", "starting kit=%{public}s",
        kitRegistered ? "registered" : "unavailable");
    return nullptr;
}

napi_value Stop(napi_env env, napi_callback_info)
{
    StopService();
    napi_value value {};
    napi_get_undefined(env, &value);
    return value;
}

} // namespace

void RegisterGamepad(napi_env env, napi_value exports)
{
    const napi_property_descriptor descriptors[] = {
        {"gamepadStart", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"gamepadStop", nullptr, Stop, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
}
