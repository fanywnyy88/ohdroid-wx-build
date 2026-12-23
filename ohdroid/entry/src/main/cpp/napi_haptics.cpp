// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's vibrator HAL listens on vsock 5557 and sends the scores its
// Android callers build, in the AHV1 frame format Andarium documents for the
// same HAL. This client keeps one connection while the haptics switch is on
// and the App is in front, hands each frame to the page as a small JSON
// descriptor, and answers with the HAL's acknowledgement so its diagnostics
// see what became of it. Only the device target (0) is the guest's: the
// targets from 16 belong to game controllers, which this product has none of.

#include <napi/native_api.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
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

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x4000
#endif

namespace {

constexpr std::uint32_t HapticsPort = 5557;
constexpr std::size_t HeaderSize = 8;
constexpr std::size_t MaximumPayload = 4096;
constexpr std::size_t EventSize = 20;
constexpr std::uint8_t FirstControllerTarget = 16;
constexpr std::uint16_t TypePlay = 1;
constexpr std::uint16_t TypeIntensity = 2;
constexpr std::uint16_t TypeStop = 3;
constexpr std::uint16_t TypeAcknowledgement = 16;

using Clock = std::chrono::steady_clock;

napi_threadsafe_function callback = nullptr;
std::thread worker;
std::atomic<bool> running {false};
std::mutex stateLock;
int streamFd = -1;

int ConnectGuest()
{
    void *library = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!library)
        return -ENOTCONN;
    using ConnectVsock = int (*)(std::uint32_t, std::uint32_t);
    const auto connect = reinterpret_cast<ConnectVsock>(dlsym(library, "UmlWorkerConnectVsock"));
    const int fd = connect ? connect(HapticsPort, 1000) : -ENOTSUP;
    dlclose(library);
    return fd;
}

std::uint16_t Load16(const std::uint8_t *bytes)
{
    return static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8));
}

std::uint32_t Load32(const std::uint8_t *bytes)
{
    return static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

void Store16(std::uint8_t *bytes, std::uint16_t value)
{
    bytes[0] = static_cast<std::uint8_t>(value);
    bytes[1] = static_cast<std::uint8_t>(value >> 8U);
}

void Store32(std::uint8_t *bytes, std::uint32_t value)
{
    bytes[0] = static_cast<std::uint8_t>(value);
    bytes[1] = static_cast<std::uint8_t>(value >> 8U);
    bytes[2] = static_cast<std::uint8_t>(value >> 16U);
    bytes[3] = static_cast<std::uint8_t>(value >> 24U);
}

float LoadFloat(const std::uint8_t *bytes)
{
    const std::uint32_t bits = Load32(bytes);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// Whole AHV1 frames out of the stream, in arrival order. A frame that breaks
// the format ends the connection, as the guest's own contract says.
class FrameReader {
public:
    // 1: `frame` is whole; 0: more bytes are needed; -1: malformed.
    int Feed(const std::uint8_t *data, std::size_t size, std::uint16_t &type,
        std::vector<std::uint8_t> &payload)
    {
        buffer_.insert(buffer_.end(), data, data + size);
        for (;;) {
            if (buffer_.size() < HeaderSize)
                return 0;
            if (std::memcmp(buffer_.data(), "AHV1", 4) != 0)
                return -1;
            const std::uint16_t frameType = Load16(buffer_.data() + 4);
            const std::uint16_t length = Load16(buffer_.data() + 6);
            if (length > MaximumPayload)
                return -1;
            if (frameType == TypePlay) {
                if (length <= 8 || (length - 8) % EventSize != 0 || (length - 8) / EventSize > 128)
                    return -1;
            } else if (frameType == TypeIntensity) {
                if (length != 12)
                    return -1;
            } else if (frameType == TypeStop) {
                if (length != 8)
                    return -1;
            } else {
                return -1;
            }
            const std::size_t total = HeaderSize + length;
            if (buffer_.size() < total)
                return 0;
            type = frameType;
            payload.assign(buffer_.begin() + HeaderSize, buffer_.begin() + total);
            buffer_.erase(buffer_.begin(), buffer_.begin() + total);
            return 1;
        }
    }

private:
    std::vector<std::uint8_t> buffer_;
};

bool SendAll(int fd, const void *data, std::size_t size)
{
    const auto *bytes = static_cast<const std::uint8_t *>(data);
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t count = send(fd, bytes + sent, size - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        sent += static_cast<std::size_t>(count);
    }
    return true;
}

// The host's answer: sequence, microseconds from receipt to the handoff, and
// what became of the frame.
void Acknowledge(int fd, std::uint32_t sequence, std::uint32_t microseconds, std::uint8_t result)
{
    std::array<std::uint8_t, 17> message {};
    std::memcpy(message.data(), "AHV1", 4);
    Store16(message.data() + 4, TypeAcknowledgement);
    Store16(message.data() + 6, 9);
    Store32(message.data() + 8, sequence);
    Store32(message.data() + 12, microseconds);
    message[16] = result;
    if (!SendAll(fd, message.data(), message.size()))
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, "OhdroidHaptics", "acknowledgement failed");
}

void CallJs(napi_env env, napi_value jsCallback, void *, void *data)
{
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
}

// Hands a descriptor to the page; false when the call queue refused it.
bool Publish(const std::string &json)
{
    auto *text = new (std::nothrow) std::string(json);
    if (text == nullptr)
        return false;
    if (napi_call_threadsafe_function(callback, text, napi_tsfn_nonblocking) != napi_ok) {
        delete text;
        return false;
    }
    return true;
}

// The frame's descriptor for the page, or empty when it is not the device's.
std::string Describe(std::uint16_t type, const std::vector<std::uint8_t> &payload,
    std::uint32_t &sequence, bool &forDevice)
{
    char text[128];
    const std::uint8_t target = payload.empty() ? 0 : payload[0];
    forDevice = target < FirstControllerTarget;
    if (type == TypeStop) {
        sequence = Load32(payload.data() + 4);
        std::snprintf(text, sizeof(text), "{\"kind\":3}");
        return text;
    }
    if (type == TypeIntensity) {
        sequence = Load32(payload.data() + 4);
        const float intensity = LoadFloat(payload.data() + 8);
        if (!std::isfinite(intensity) || intensity <= 0 || intensity > 1)
            return {};
        std::snprintf(text, sizeof(text), "{\"kind\":2,\"intensity\":%.3f}", intensity);
        return text;
    }
    // PLAY: the score lasts until its last event ends; the device's time
    // vibration takes that one span and ignores the per-event shape.
    sequence = Load32(payload.data() + 4);
    std::uint32_t duration = 0;
    float intensity = 0;
    const std::size_t count = (payload.size() - 8) / EventSize;
    for (std::size_t index = 0; index < count; ++index) {
        const std::uint8_t *event = payload.data() + 8 + index * EventSize;
        const std::uint32_t start = Load32(event + 4);
        const std::uint32_t span = Load32(event + 8);
        duration = std::max(duration, start + span);
        const float value = LoadFloat(event + 12);
        if (std::isfinite(value))
            intensity = std::max(intensity, std::clamp(value, 0.0F, 1.0F));
    }
    if (duration == 0)
        duration = 1;
    std::snprintf(text, sizeof(text), "{\"kind\":1,\"duration\":%u,\"intensity\":%.3f}",
        duration, intensity);
    return text;
}

void ReadLoop(int fd)
{
    FrameReader reader;
    std::array<std::uint8_t, 4096> buffer {};
    while (running.load()) {
        pollfd entry {fd, POLLIN, 0};
        const int ready = poll(&entry, 1, 500);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0)
            return;
        if (ready == 0)
            continue;
        const ssize_t count = recv(fd, buffer.data(), buffer.size(), 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return;
        const auto receivedAt = Clock::now();
        std::size_t offset = 0;
        for (;;) {
            std::uint16_t type = 0;
            std::vector<std::uint8_t> payload;
            const std::size_t available = static_cast<std::size_t>(count) - offset;
            const int result = reader.Feed(buffer.data() + offset, available, type, payload);
            if (result < 0)
                return;
            offset = static_cast<std::size_t>(count); // the reader holds every byte read
            if (result == 0)
                break;
            std::uint32_t sequence = 0;
            bool forDevice = false;
            const std::string json = Describe(type, payload, sequence, forDevice);
            if (!forDevice) {
                Acknowledge(fd, sequence, 0, 2);
                continue;
            }
            const bool queued = !json.empty() && Publish(json);
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now() - receivedAt).count();
            Acknowledge(fd, sequence, static_cast<std::uint32_t>(std::clamp<std::int64_t>(
                elapsed, 0, 0xffffffff)), queued ? 0 : 2);
        }
    }
}

void RunHaptics()
{
    while (running.load()) {
        const int fd = ConnectGuest();
        if (fd < 0) {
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
        }
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidHaptics", "connected port=%{public}u fd=%{public}d",
            HapticsPort, fd);
        ReadLoop(fd);
        {
            const std::lock_guard lock(stateLock);
            if (streamFd == fd)
                streamFd = -1;
        }
        close(fd);
        if (running.load()) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidHaptics", "disconnected");
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }
}

void StopService()
{
    {
        const std::lock_guard lock(stateLock);
        if (!running.exchange(false))
            return;
        if (streamFd >= 0)
            shutdown(streamFd, SHUT_RDWR);
    }
    if (worker.joinable())
        worker.join();
    if (callback != nullptr) {
        napi_release_threadsafe_function(callback, napi_tsfn_release);
        callback = nullptr;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidHaptics", "stopped");
}

napi_value Start(napi_env env, napi_callback_info info)
{
    std::size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1)
        return nullptr;
    const std::lock_guard lock(stateLock);
    if (running.load())
        return nullptr;
    napi_value name {};
    napi_create_string_utf8(env, "ohdroid.haptics", NAPI_AUTO_LENGTH, &name);
    if (napi_create_threadsafe_function(env, argv[0], nullptr, name, 0, 1, nullptr, nullptr, nullptr,
            CallJs, &callback) != napi_ok)
        return nullptr;
    running = true;
    try {
        worker = std::thread(RunHaptics);
    } catch (...) {
        running = false;
        napi_release_threadsafe_function(callback, napi_tsfn_release);
        callback = nullptr;
        return nullptr;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidHaptics", "starting");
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

void RegisterHaptics(napi_env env, napi_value exports)
{
    const napi_property_descriptor descriptors[] = {
        {"hapticsStart", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"hapticsStop", nullptr, Stop, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
}
