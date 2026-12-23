// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's Bluetooth HAL listens on vsock 5561 and passes the Android
// stack's HCI packets to the host, which is the LE controller: commands from
// the guest, events and ACL data back, in order. This client keeps the one
// stream, answers the HAL's OPEN with READY when the page says the controller
// is up, and hands each frame to the page as a small JSON descriptor. The page
// owns the controller semantics, because only it can reach the device's
// Bluetooth stack. Wire format: android/lineage-24/overlay/bluetooth/
// bluetooth_wire.hpp in Kernarium.

#include <napi/native_api.h>

#include <atomic>
#include <array>
#include <cerrno>
#include <chrono>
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

constexpr std::uint32_t BluetoothPort = 5561;
constexpr std::size_t HelloSize = 8;
constexpr std::size_t MaxAclData = 251;
constexpr std::size_t MaxControlBody = 32;
constexpr std::uint8_t TypeCommand = 0x01;
constexpr std::uint8_t TypeAcl = 0x02;
constexpr std::uint8_t TypeEvent = 0x04;
constexpr std::uint8_t TypeControl = 0x80;
constexpr std::uint8_t ControlReady = 2;

napi_threadsafe_function callback = nullptr;
std::thread worker;
std::atomic<bool> running {false};
// Set once the page has the Bluetooth access: an OPEN is then answered with
// READY here, on the stream's thread, because the page's thread can be busy
// with the guest's console and the HAL waits sixteen seconds.
std::atomic<bool> accessGranted {false};
std::mutex stateLock;
int streamFd = -1;

int ConnectGuest()
{
    void *library = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!library)
        return -ENOTCONN;
    using ConnectVsock = int (*)(std::uint32_t, std::uint32_t);
    const auto connect = reinterpret_cast<ConnectVsock>(dlsym(library, "UmlWorkerConnectVsock"));
    const int fd = connect ? connect(BluetoothPort, 1000) : -ENOTSUP;
    dlclose(library);
    return fd;
}

int SendAll(int fd, const void *data, std::size_t size)
{
    const auto *bytes = static_cast<const std::uint8_t *>(data);
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t count = send(fd, bytes + sent, size - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -EIO;
        sent += static_cast<std::size_t>(count);
    }
    return 0;
}

std::string Hex(const std::uint8_t *bytes, std::size_t size)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(size * 2);
    for (std::size_t index = 0; index < size; ++index) {
        text.push_back(digits[bytes[index] >> 4U]);
        text.push_back(digits[bytes[index] & 0x0FU]);
    }
    return text;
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

void Publish(std::string json)
{
    auto *text = new (std::nothrow) std::string(std::move(json));
    if (text == nullptr)
        return;
    if (napi_call_threadsafe_function(callback, text, napi_tsfn_nonblocking) != napi_ok)
        delete text;
}

// One hello from the HAL, then frames. A hello or frame that breaks the wire
// ends the stream, as the HAL's contract says.
class FrameReader {
public:
    void Add(const std::uint8_t *data, std::size_t size)
    {
        buffer_.insert(buffer_.end(), data, data + size);
    }

    // 1: `json` describes a frame; 0: more bytes are needed; -1: malformed.
    int Next(std::string &json)
    {
        if (!greeted_) {
            if (buffer_.size() < HelloSize)
                return 0;
            static constexpr std::uint8_t hello[HelloSize] = {'K', 'B', 'L', 'E', 1, 0, 0, 0};
            if (std::memcmp(buffer_.data(), hello, HelloSize) != 0)
                return -1;
            buffer_.erase(buffer_.begin(), buffer_.begin() + HelloSize);
            greeted_ = true;
        }
        if (buffer_.empty())
            return 0;
        const std::uint8_t type = buffer_[0];
        // The header follows the type byte: the command's opcode and length, the
        // ACL handle and length, or the control kind and length.
        std::size_t header = 0;
        if (type == TypeCommand)
            header = 3;
        else if (type == TypeAcl)
            header = 4;
        else if (type == TypeControl)
            header = 2;
        else
            return -1;
        if (buffer_.size() < 1 + header)
            return 0;
        const std::uint8_t *frame = buffer_.data() + 1;
        std::size_t length = 0;
        if (type == TypeCommand) {
            length = frame[2];
        } else if (type == TypeAcl) {
            length = static_cast<std::size_t>(frame[2]) | (static_cast<std::size_t>(frame[3]) << 8U);
            if (length > MaxAclData)
                return -1;
        } else {
            length = frame[1];
            if (length > MaxControlBody)
                return -1;
        }
        if (buffer_.size() < 1 + header + length)
            return 0;
        if (type == TypeControl) {
            const std::uint8_t kind = frame[0];
            if (kind != 1 && kind != 3) // the HAL sends OPEN and CLOSED only
                return -1;
            json = "{\"kind\":" + std::to_string(kind) + "}";
        } else if (type == TypeCommand) {
            const std::uint16_t opcode = static_cast<std::uint16_t>(
                frame[0] | (frame[1] << 8U));
            char prefix[48];
            std::snprintf(prefix, sizeof(prefix), "{\"cmd\":%u,\"params\":\"", opcode);
            json = std::string(prefix) + Hex(frame + 3, length) + "\"}";
        } else {
            const std::uint16_t handle = static_cast<std::uint16_t>(
                frame[0] | (frame[1] << 8U));
            json = "{\"acl\":" + std::to_string(handle) + ",\"data\":\"" +
                Hex(frame + 4, length) + "\"}";
        }
        buffer_.erase(buffer_.begin(), buffer_.begin() + 1 + header + length);
        return 1;
    }

private:
    std::vector<std::uint8_t> buffer_;
    bool greeted_ = false;
};

void ReadLoop(int fd)
{
    FrameReader reader;
    std::vector<std::uint8_t> buffer(4096);
    const int error = SendAll(fd, "KBLE\x01\x00\x00\x00", HelloSize);
    if (error)
        return;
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
        reader.Add(buffer.data(), static_cast<std::size_t>(count));
        for (;;) {
            std::string json;
            const int result = reader.Next(json);
            if (result < 0)
                return;
            if (result == 0)
                break;
            if (json == "{\"kind\":1}") {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidBluetooth",
                    "open access=%{public}d", accessGranted.load() ? 1 : 0);
                if (accessGranted.load()) {
                    // The HAL's OPEN, answered on this thread for the sixteen
                    // seconds its initialization waits.
                    static constexpr std::array<std::uint8_t, 3> ready {0x80, 0x02, 0x00};
                    if (SendAll(fd, ready.data(), ready.size()) != 0)
                        return;
                    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidBluetooth", "ready sent");
                    continue;
                }
            }
            Publish(std::move(json));
        }
    }
}

void RunBluetooth()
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
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidBluetooth",
            "connected port=%{public}u fd=%{public}d", BluetoothPort, fd);
        ReadLoop(fd);
        {
            const std::lock_guard lock(stateLock);
            if (streamFd == fd)
                streamFd = -1;
        }
        close(fd);
        if (running.load()) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidBluetooth", "disconnected");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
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
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidBluetooth", "stopped");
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
    napi_create_string_utf8(env, "ohdroid.bluetooth", NAPI_AUTO_LENGTH, &name);
    if (napi_create_threadsafe_function(env, argv[0], nullptr, name, 0, 1, nullptr, nullptr, nullptr,
            CallJs, &callback) != napi_ok)
        return nullptr;
    running = true;
    try {
        worker = std::thread(RunBluetooth);
    } catch (...) {
        running = false;
        napi_release_threadsafe_function(callback, napi_tsfn_release);
        callback = nullptr;
    }
    return nullptr;
}

napi_value Stop(napi_env env, napi_callback_info)
{
    StopService();
    napi_value value {};
    napi_get_undefined(env, &value);
    return value;
}

bool WriteFrame(const std::uint8_t *frame, std::size_t size)
{
    const std::lock_guard lock(stateLock);
    if (streamFd < 0)
        return false;
    return SendAll(streamFd, frame, size) == 0;
}

// READY: the controller was reset and can answer the stack's commands.
napi_value Ready(napi_env env, napi_callback_info)
{
    std::array<std::uint8_t, 3> frame {TypeControl, ControlReady, 0};
    (void)WriteFrame(frame.data(), frame.size());
    napi_value value {};
    napi_get_undefined(env, &value);
    return value;
}

// An HCI event: code and parameters from the UTF-8 hex the page holds.
napi_value Event(napi_env env, napi_callback_info info)
{
    std::size_t argc = 2;
    napi_value argv[2] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    std::int32_t code = 0;
    char text[600] = {0};
    std::size_t length = 0;
    if (argc < 2)
        return nullptr;
    napi_get_value_int32(env, argv[0], &code);
    if (napi_get_value_string_utf8(env, argv[1], text, sizeof(text), &length) != napi_ok)
        return nullptr;
    std::vector<std::uint8_t> frame {TypeEvent, static_cast<std::uint8_t>(code)};
    const std::size_t bytes = length / 2;
    frame.push_back(static_cast<std::uint8_t>(bytes > 255 ? 255 : bytes));
    for (std::size_t index = 0; index < bytes && index < 255; ++index) {
        unsigned value = 0;
        if (std::sscanf(text + index * 2, "%2x", &value) != 1)
            return nullptr;
        frame.push_back(static_cast<std::uint8_t>(value));
    }
    (void)WriteFrame(frame.data(), frame.size());
    return nullptr;
}

// One ACL data packet: the handle and PB/BC flags word, and the payload from
// the UTF-8 hex the page holds. The wire allows 251 payload bytes.
napi_value Acl(napi_env env, napi_callback_info info)
{
    std::size_t argc = 2;
    napi_value argv[2] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    std::uint32_t handleFlags = 0;
    char text[600] = {0};
    std::size_t length = 0;
    if (argc < 2)
        return nullptr;
    if (napi_get_value_uint32(env, argv[0], &handleFlags) != napi_ok ||
        napi_get_value_string_utf8(env, argv[1], text, sizeof(text), &length) != napi_ok)
        return nullptr;
    const std::size_t bytes = length / 2;
    if (bytes > MaxAclData || handleFlags > 0xffff)
        return nullptr;
    std::vector<std::uint8_t> frame {TypeAcl,
        static_cast<std::uint8_t>(handleFlags & 0xff), static_cast<std::uint8_t>(handleFlags >> 8U),
        static_cast<std::uint8_t>(bytes & 0xff), static_cast<std::uint8_t>(bytes >> 8U)};
    frame.reserve(5 + bytes);
    for (std::size_t index = 0; index < bytes; ++index) {
        unsigned value = 0;
        if (std::sscanf(text + index * 2, "%2x", &value) != 1)
            return nullptr;
        frame.push_back(static_cast<std::uint8_t>(value));
    }
    (void)WriteFrame(frame.data(), frame.size());
    return nullptr;
}

// The page's Bluetooth access, for answering the HAL's OPEN on its own thread.
napi_value SetAccess(napi_env env, napi_callback_info info)
{
    std::size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    bool granted = false;
    if (argc >= 1)
        napi_get_value_bool(env, argv[0], &granted);
    accessGranted.store(granted);
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidBluetooth", "access set=%{public}d", granted ? 1 : 0);
    napi_value value {};
    napi_get_undefined(env, &value);
    return value;
}

} // namespace

void RegisterBluetooth(napi_env env, napi_value exports)
{
    const napi_property_descriptor descriptors[] = {
        {"bluetoothStart", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"bluetoothStop", nullptr, Stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"bluetoothReady", nullptr, Ready, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"bluetoothSetAccess", nullptr, SetAccess, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"bluetoothEvent", nullptr, Event, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"bluetoothAcl", nullptr, Acl, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
}
