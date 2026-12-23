// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's motion sub-HAL listens on vsock 5556 and tells the host which
// sensors applications use, in the ANC1/ANC2/ANC3 control frames Andarium
// documents for the same HAL. While the session runs this client keeps one
// connection, hands each demand to the page as a small JSON descriptor, and
// writes the page's samples as 20-byte ANS1 records: Android's sensor type
// (1 accelerometer, 4 gyroscope) and three IEEE floats in the device's frame.
// A sensor is read only while the latest frame says an application uses it;
// before the first frame both are read, as the guest's contract says.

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

constexpr std::uint32_t MotionPort = 5556;
constexpr std::size_t ControlSize = 16;
constexpr std::size_t CompassControlSize = 20;
constexpr std::size_t SampleSize = 20;
constexpr std::uint32_t AccelerometerType = 1;
constexpr std::uint32_t GyroscopeType = 4;
constexpr std::uint32_t AccelerometerBit = 1;
constexpr std::uint32_t GyroscopeBit = 2;
constexpr std::uint32_t BothSensors = AccelerometerBit | GyroscopeBit;

napi_threadsafe_function callback = nullptr;
std::thread worker;
std::atomic<bool> running {false};
std::mutex stateLock;
int streamFd = -1;
// The latest demand: which sensors to read. Until the guest's first frame
// says otherwise both are read.
std::uint32_t activeMask = BothSensors;

int ConnectGuest()
{
    void *library = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!library)
        return -ENOTCONN;
    using ConnectVsock = int (*)(std::uint32_t, std::uint32_t);
    const auto connect = reinterpret_cast<ConnectVsock>(dlsym(library, "UmlWorkerConnectVsock"));
    const int fd = connect ? connect(MotionPort, 1000) : -ENOTSUP;
    dlclose(library);
    return fd;
}

std::uint32_t Load32(const std::uint8_t *bytes)
{
    return static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

void Store32(std::uint8_t *bytes, std::uint32_t value)
{
    bytes[0] = static_cast<std::uint8_t>(value);
    bytes[1] = static_cast<std::uint8_t>(value >> 8U);
    bytes[2] = static_cast<std::uint8_t>(value >> 16U);
    bytes[3] = static_cast<std::uint8_t>(value >> 24U);
}

void StoreFloat(std::uint8_t *bytes, float value)
{
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    Store32(bytes, bits);
}

// Whole ANC frames out of the stream. The first three bytes and the fourth
// select the frame: "ANC1" and "ANC2" carry two periods, "ANC3" three.
class FrameReader {
public:
    void Add(const std::uint8_t *data, std::size_t size)
    {
        buffer_.insert(buffer_.end(), data, data + size);
    }

    // 1: `frame` is whole; 0: more bytes are needed; -1: malformed.
    int Next(std::vector<std::uint8_t> &frame)
    {
        if (buffer_.size() < 4)
            return 0;
        if (std::memcmp(buffer_.data(), "ANC", 3) != 0)
            return -1;
        const std::uint8_t version = buffer_[3];
        const std::size_t total = version == '3' ? CompassControlSize : ControlSize;
        if (version != '1' && version != '2' && version != '3')
            return -1;
        if (buffer_.size() < total)
            return 0;
        frame.assign(buffer_.begin(), buffer_.begin() + total);
        buffer_.erase(buffer_.begin(), buffer_.begin() + total);
        return 1;
    }

private:
    std::vector<std::uint8_t> buffer_;
};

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

void Publish(const std::string &json)
{
    auto *text = new (std::nothrow) std::string(json);
    if (text == nullptr)
        return;
    if (napi_call_threadsafe_function(callback, text, napi_tsfn_nonblocking) != napi_ok)
        delete text;
}

// The frame's demand for the page: the active sensors and their periods in
// microseconds, the unit the frames carry.
void ApplyFrame(const std::vector<std::uint8_t> &frame)
{
    const std::uint32_t mask = Load32(frame.data() + 4);
    const std::uint32_t accel = Load32(frame.data() + 8);
    const std::uint32_t gyro = Load32(frame.data() + 12);
    {
        const std::lock_guard lock(stateLock);
        activeMask = mask & BothSensors;
    }
    char text[96];
    std::snprintf(text, sizeof(text), "{\"mask\":%u,\"accelUs\":%u,\"gyroUs\":%u}",
        mask, accel, gyro);
    Publish(text);
}

void ReadLoop(int fd)
{
    FrameReader reader;
    std::array<std::uint8_t, 512> buffer {};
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
            std::vector<std::uint8_t> frame;
            const int result = reader.Next(frame);
            if (result < 0)
                return;
            if (result == 0)
                break;
            ApplyFrame(frame);
        }
    }
}

void RunMotion()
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
            activeMask = BothSensors;
        }
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidMotion",
            "connected port=%{public}u fd=%{public}d", MotionPort, fd);
        ReadLoop(fd);
        {
            const std::lock_guard lock(stateLock);
            if (streamFd == fd)
                streamFd = -1;
        }
        close(fd);
        if (running.load()) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidMotion", "disconnected");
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
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidMotion", "stopped");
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
    napi_create_string_utf8(env, "ohdroid.motion", NAPI_AUTO_LENGTH, &name);
    if (napi_create_threadsafe_function(env, argv[0], nullptr, name, 0, 1, nullptr, nullptr, nullptr,
            CallJs, &callback) != napi_ok)
        return nullptr;
    running = true;
    try {
        worker = std::thread(RunMotion);
    } catch (...) {
        running = false;
        napi_release_threadsafe_function(callback, napi_tsfn_release);
        callback = nullptr;
        return nullptr;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidMotion", "starting");
    return nullptr;
}

napi_value Stop(napi_env env, napi_callback_info)
{
    StopService();
    napi_value value {};
    napi_get_undefined(env, &value);
    return value;
}

// One reading for the guest: type 1 or 4, the device-frame values and the
// status a magnetic field carries (0 for the others). A sample the guest's
// latest frame does not ask for is dropped here, not queued.
napi_value Sample(napi_env env, napi_callback_info info)
{
    std::size_t argc = 4;
    napi_value argv[4] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 4)
        return nullptr;
    std::int32_t type = 0;
    double values[3] = {0, 0, 0};
    napi_get_value_int32(env, argv[0], &type);
    for (int index = 0; index < 3; ++index)
        napi_get_value_double(env, argv[index + 1], &values[index]);
    if ((type != AccelerometerType && type != GyroscopeType) ||
        !std::isfinite(values[0]) || !std::isfinite(values[1]) || !std::isfinite(values[2]))
        return nullptr;
    std::array<std::uint8_t, SampleSize> record {};
    std::memcpy(record.data(), "ANS1", 4);
    Store32(record.data() + 4, static_cast<std::uint32_t>(type));
    for (int index = 0; index < 3; ++index)
        StoreFloat(record.data() + 8 + index * 4, static_cast<float>(values[index]));

    const std::lock_guard lock(stateLock);
    const std::uint32_t wanted = type == AccelerometerType ? AccelerometerBit : GyroscopeBit;
    if ((activeMask & wanted) == 0 || streamFd < 0)
        return nullptr;
    const ssize_t sent = send(streamFd, record.data(), record.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        // A guest that cannot take a reading now must not be given an old
        // one later, as the protocol's host side says: end the connection
        // and let the reader make a new one.
        shutdown(streamFd, SHUT_RDWR);
    }
    return nullptr;
}

} // namespace

void RegisterMotion(napi_env env, napi_value exports)
{
    const napi_property_descriptor descriptors[] = {
        {"motionStart", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"motionStop", nullptr, Stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"motionSample", nullptr, Sample, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
}
