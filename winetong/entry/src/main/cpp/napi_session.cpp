// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_frontend.hpp"
#include "wine_ctl.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/auxv.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace {

[[clang::no_destroy]] NativeFrontend frontend;

bool IsWineTongDpi(std::uint32_t dpi)
{
    return (dpi >= 96 && dpi <= 240 && dpi % 24 == 0) ||
        dpi == 288 || dpi == 336 || dpi == 384;
}

napi_value Start(napi_env env, napi_callback_info info)
{
    size_t argc = 14;
    napi_value argv[14]{};
    int32_t download = -1;
    uint32_t width = 0, height = 0, dpi = 0, cpuCount = 0, memoryMiB = 0, renderer = 0;
    bool probe = false;
    bool audio = false;
    std::string cache, files;
    ShellMedia seed;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc != 14 ||
        !GetPath(env, argv[0], cache) || !GetPath(env, argv[1], files) ||
        !GetMedia(env, argv + 2, seed) ||
        napi_get_value_int32(env, argv[5], &download) != napi_ok ||
        (download != -1 && download < 3) ||
        napi_get_value_uint32(env, argv[6], &width) != napi_ok ||
        napi_get_value_uint32(env, argv[7], &height) != napi_ok ||
        napi_get_value_uint32(env, argv[8], &dpi) != napi_ok || !IsWineTongDpi(dpi) ||
        napi_get_value_bool(env, argv[9], &probe) != napi_ok || (probe && download < 3) ||
        napi_get_value_uint32(env, argv[10], &cpuCount) != napi_ok ||
        cpuCount < 1 || cpuCount > UML_OHOS_MAX_CPUS ||
        napi_get_value_uint32(env, argv[11], &memoryMiB) != napi_ok ||
        memoryMiB < 512 || memoryMiB > 4096 || memoryMiB % 512 != 0 ||
        napi_get_value_bool(env, argv[12], &audio) != napi_ok ||
        napi_get_value_uint32(env, argv[13], &renderer) != napi_ok ||
        renderer > WINETONG_CTL_RENDERER_MASK)
        return Number(env, -EINVAL);

    return Number(env, frontend.Start(cache, true, width, height, cpuCount,
        [&](const FrontendChannels &channels, int &console, int &control) {
            const auto path = files + "/drive_c";
            if (mkdir(path.c_str(), 0700) < 0 && errno != EEXIST)
                return -errno;
            DesktopFd drive;
            drive.reset(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (drive.get() < 0)
                return -errno;
            if (download >= 3) {
                struct stat status{};
                if (fstat(download, &status) != 0)
                    return -errno;
                if (!S_ISDIR(status.st_mode))
                    return -ENOTDIR;
            }
            auto request = channels.Request();
            request.disk_directory = files.c_str();
            request.disk_name = probe ? "winetong-hostfs-probe.img" : "winetong-ubuntu-26.04-wine11-direct-amd64.img";
            request.disk_size = static_cast<std::uint64_t>(WINETONG_DISK_SIZE_MIB) << 20;
            request.disk_seed = seed;
            auto &args = request.session;
            args.guest_memory_bytes = static_cast<std::uint64_t>(memoryMiB) << 20;
            args.share_fds[0] = drive.get();
            args.share_fds[1] = download;
            args.enable_network = 1;
            args.enable_vsock = 1;
            args.enable_audio = audio ? 1 : 0;
            args.control_port = WINETONG_CTL_VSOCK_PORT;
            args.control_timeout_ms = 30000;
            const auto scale = "winetong_dpi=" + std::to_string(dpi);
            const auto graphics = "winetong_dx_engine=" + std::to_string(renderer);
            // The disk's first GPT partition carries the Ubuntu root directly;
            // no initramfs is passed to the kernel. The probe marker stays
            // last so the optional-argument count below excludes only it.
            const char *const arguments[] = {"LANG=C.UTF-8", "winetong_hostfs=1", scale.c_str(), graphics.c_str(),
                "ip=dhcp", "root=/dev/ubda1", "rootfstype=ext4",
                "init=/usr/local/sbin/uml-init", "rw", "winetong_hostfs_probe=1"};
            args.guest_args = arguments;
            args.guest_arg_count = probe ? std::size(arguments) : std::size(arguments) - 1;
            return LaunchWorkerThread(request, console, control);
        }));
}

// Sends one complete control frame to the guest ctl service over the session
// relay. The caller passes header and payload as one buffer; a shorter buffer
// or a header whose payload_length disagrees with it is rejected, so a frame
// can never be split into partial writes by the caller. Returns the number of
// bytes written, or -errno. If the socket takes only part of the frame before
// failing, the protocol recovers by reconnecting and issuing TaskQuery with
// the same request_id.
napi_value CtlSend(napi_env env, napi_callback_info info)
{
    size_t argc = 1, length = 0;
    napi_value bytes{};
    void *data = nullptr;
    const int fd = frontend.ControlFd();

    if (napi_get_cb_info(env, info, &argc, &bytes, nullptr, nullptr) != napi_ok || argc != 1 ||
        napi_get_arraybuffer_info(env, bytes, &data, &length) != napi_ok || !length)
        return Number(env, -EINVAL);
    if (fd < 0)
        return Number(env, -ENOTCONN);
    if (length < WINETONG_CTL_HEADER_SIZE ||
        length > WINETONG_CTL_HEADER_SIZE + WINETONG_CTL_MAX_PAYLOAD)
        return Number(env, -EINVAL);
    struct winetong_ctl_header header{};
    if (winetong_ctl_decode_header(&header, static_cast<const uint8_t *>(data)) != 0 ||
        header.payload_length != length - WINETONG_CTL_HEADER_SIZE)
        return Number(env, -EINVAL);

    const auto *frame = static_cast<const uint8_t *>(data);
    size_t done = 0;
    while (done < length) {
        const ssize_t sent = send(fd, frame + done, length - done, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR)
                continue;
            return Number(env, -errno);
        }
        done += static_cast<size_t>(sent);
    }
    return Number(env, static_cast<int>(done));
}

// Reads available control bytes without blocking. A failed or closed
// connection produces EOF on the relay stream.
napi_value CtlRead(napi_env env, napi_callback_info)
{
    uint8_t frame[WINETONG_CTL_HEADER_SIZE + WINETONG_CTL_MAX_PAYLOAD];
    const int fd = frontend.ControlFd();
    ssize_t received = 0;
    int error = 0;
    bool pending = false;

    if (fd < 0) {
        error = -ENOTCONN;
    } else {
        for (;;) {
            received = recv(fd, frame, sizeof(frame), 0);
            if (received < 0 && errno == EINTR)
                continue;
            break;
        }
        if (received < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                pending = true;
            } else {
                error = -errno;
            }
        } else if (received == 0) {
            error = -ECONNRESET;
        }
    }

    napi_value value{}, bytes{}, pendingValue{}, nullValue{};
    void *buffer = nullptr;
    if (napi_create_object(env, &value) != napi_ok)
        return nullptr;
    if (received > 0) {
        if (napi_create_arraybuffer(env, static_cast<size_t>(received), &buffer, &bytes) != napi_ok)
            return nullptr;
        std::memcpy(buffer, frame, static_cast<size_t>(received));
        napi_set_named_property(env, value, "bytes", bytes);
    } else {
        napi_get_null(env, &nullValue);
        napi_set_named_property(env, value, "bytes", nullValue);
    }
    napi_get_boolean(env, pending, &pendingValue);
    napi_set_named_property(env, value, "pending", pendingValue);
    napi_set_named_property(env, value, "error", Number(env, error));
    return value;
}

// SPIKE(dynamic-resolution): plants an environment variable in this process
// before any session starts, so a stock device can arm the worker's
// UML_OHOS_SCANOUT_SPIKE trigger through an ability start parameter. The
// batch-B implementation replaces this with its own size-request channel.
bool SpikeText(napi_env env, napi_value argument, std::string &text)
{
    size_t length = 0;
    if (napi_get_value_string_utf8(env, argument, nullptr, 0, &length) != napi_ok || !length)
        return false;
    text.resize(length + 1);
    if (napi_get_value_string_utf8(env, argument, text.data(), text.size(), &length) != napi_ok)
        return false;
    text.resize(length);
    return true;
}

napi_value SpikeEnv(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2]{};
    std::string name;
    std::string value;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc != 2 ||
        !SpikeText(env, argv[0], name) || !SpikeText(env, argv[1], value))
        return Number(env, -EINVAL);
    return Number(env, setenv(name.c_str(), value.c_str(), 1) == 0 ? 0 : -errno);
}

// CPU and kernel identity for the field diagnostics record. HWCAP/HWCAP2
// answer whether the host AArch64 code can rely on a feature; the uname and
// page-size fields identify the OHOS kernel the worker runs on.
napi_value CpuFeatures(napi_env env, napi_callback_info)
{
    struct utsname identity{};
    const bool named = uname(&identity) == 0;
    char text[256];
    const int length = std::snprintf(text, sizeof(text),
        "hwcap=0x%lx hwcap2=0x%lx page=%ld sysname=%s release=%s machine=%s",
        getauxval(AT_HWCAP), getauxval(AT_HWCAP2), sysconf(_SC_PAGESIZE),
        named ? identity.sysname : "?", named ? identity.release : "?",
        named ? identity.machine : "?");
    if (length < 0 || static_cast<std::size_t>(length) >= sizeof(text))
        return nullptr;
    napi_value value{};
    if (napi_create_string_utf8(env, text, static_cast<std::size_t>(length), &value) != napi_ok)
        return nullptr;
    return value;
}

napi_value Init(napi_env env, napi_value exports)
{
    frontend.Export(env, exports, false);
    const napi_property_descriptor descriptors[] = {
        {"start", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"ctlSend", nullptr, CtlSend, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"ctlRead", nullptr, CtlRead, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"spikeEnv", nullptr, SpikeEnv, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"cpuFeatures", nullptr, CpuFeatures, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
    ExportDesktopIme(env, exports);
    return exports;
}

napi_module module = {1, 0, nullptr, Init, "winetong_session", nullptr, {0}};

} // namespace

extern "C" __attribute__((constructor)) void RegisterWineTongSession()
{
    napi_module_register(&module);
}
