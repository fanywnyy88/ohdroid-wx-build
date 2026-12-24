// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_frontend.hpp"
#include "shell_management.hpp"

#include <hilog/log.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

void RemoveManagement(const std::string &directory)
{
    if (directory.empty())
        return;
    (void)unlink((directory + "/mconsole").c_str());
    (void)rmdir(directory.c_str());
}

} // namespace

napi_value Number(napi_env env, int value)
{
    napi_value result{};
    napi_create_int32(env, value, &result);
    return result;
}

bool GetPath(napi_env env, napi_value value, std::string &path)
{
    size_t length = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok || !length)
        return false;
    path.resize(length + 1);
    if (napi_get_value_string_utf8(env, value, path.data(), path.size(), &length) != napi_ok)
        return false;
    path.resize(length);
    return !path.empty() && path.front() == '/' && path.find('\0') == std::string::npos;
}

bool GetMedia(napi_env env, const napi_value *values, ShellMedia &media)
{
    int32_t fd = -1;
    int64_t offset = -1, length = 0;
    if (napi_get_value_int32(env, values[0], &fd) != napi_ok || fd < 0 ||
        napi_get_value_int64(env, values[1], &offset) != napi_ok || offset < 0 ||
        napi_get_value_int64(env, values[2], &length) != napi_ok || length <= 0)
        return false;
    media = {fd, static_cast<uint64_t>(offset), static_cast<uint64_t>(length)};
    return true;
}

WorkerLaunchRequest FrontendChannels::Request() const
{
    WorkerLaunchRequest request;
    request.report_fd = result;
    request.session.cache_dir = directory.c_str();
    request.session.management_dir = directory.c_str();
    request.session.scanout_fd = frame;
    request.session.scanout_notify_fd = notify;
    request.session.keyboard_fd = keyboard;
    request.session.mouse_fd = mouse;
    request.session.touch_fd = touch;
    request.session.scanout_width = width;
    request.session.scanout_height = height;
    request.session.cpu_count = cpuCount;
    request.session.hvc_console = 1;
    return request;
}

int NativeFrontend::Start(const std::string &cache, bool graphics, std::uint32_t width, std::uint32_t height,
    std::uint32_t cpuCount,
    const std::function<int(const FrontendChannels &, int &, int &)> &launch)
{
    std::lock_guard lock(launchMutex_);
    if (terminal_.Running())
        return -EBUSY;
    desktop_.Reset();
    DesktopFd frame, notify, keys, pointer, touch;
    // The first mode and the fixed absolute input axes agree at boot.
    const auto extent = uml::ohos::scanoutExtent(width, height);
    if (graphics) {
        const int error = desktop_.Prepare(cache.c_str(), frame, notify, keys, pointer, touch,
            extent.width, extent.height);
        if (error) {
            desktop_.Reset();
            return -error;
        }
    }
    int fd[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fd) < 0) {
        const int error = errno;
        desktop_.Reset();
        return -error;
    }
    int console = -1;
    int sessionCtl = -1;
    RemoveManagement(management_);
    management_.clear();
    auto directory = cache + "/uml-session-XXXXXX";
    if (!mkdtemp(directory.data())) {
        const int error = errno;
        close(fd[0]);
        close(fd[1]);
        desktop_.Reset();
        return -error;
    }
    const FrontendChannels channels{directory, fd[1], frame.get(), notify.get(),
        keys.get(), pointer.get(), touch.get(), extent.width, extent.height, cpuCount};
    const int tid = launch(channels, console, sessionCtl);
    close(fd[1]);
    if (tid < 0) {
        close(fd[0]);
        desktop_.Reset();
        RemoveManagement(directory);
        return tid;
    }
    control_.reset(sessionCtl);
    // ctlRead/ctlSend poll this end without blocking; the worker's end of the
    // pair stays blocking because the runtime relay owns it.
    if (sessionCtl >= 0)
        (void)fcntl(sessionCtl, F_SETFL, fcntl(sessionCtl, F_GETFL) | O_NONBLOCK);
    const int result = terminal_.Attach(console, fd[0]);
    if (result < 0) {
        control_.reset();
        desktop_.Reset();
        RemoveManagement(directory);
    } else {
        management_ = std::move(directory);
    }
    return result < 0 ? result : tid;
}

napi_value NativeFrontend::Read(napi_env env)
{
    const auto result = terminal_.Read();
    if (result.exited) {
        control_.reset();
        desktop_.Reset();
        RemoveManagement(management_);
        management_.clear();
    }
    napi_value value{}, bytes{}, running{}, exited{}, dropped{}, guestReady{}, stage{};
    void *buffer = nullptr;
    if (napi_create_object(env, &value) != napi_ok ||
        napi_create_arraybuffer(env, result.bytes.size(), &buffer, &bytes) != napi_ok)
        return nullptr;
    if (!result.bytes.empty())
        std::memcpy(buffer, result.bytes.data(), result.bytes.size());
    napi_get_boolean(env, result.running, &running);
    napi_get_boolean(env, result.exited, &exited);
    napi_get_boolean(env, result.guestReady, &guestReady);
    napi_create_double(env, result.dropped, &dropped);
    napi_set_named_property(env, value, "bytes", bytes);
    napi_set_named_property(env, value, "running", running);
    napi_set_named_property(env, value, "exited", exited);
    napi_set_named_property(env, value, "dropped", dropped);
    napi_set_named_property(env, value, "error", Number(env, result.report.error));
    napi_set_named_property(env, value, "entry", Number(env, result.report.entry));
    napi_set_named_property(env, value, "shutdown", Number(env, result.report.shutdown));
    napi_create_string_utf8(env, result.report.stage, NAPI_AUTO_LENGTH, &stage);
    napi_set_named_property(env, value, "stage", stage);
    napi_set_named_property(env, value, "stopError", Number(env, stopError_.exchange(0)));
    napi_set_named_property(env, value, "guestReady", guestReady);
    napi_set_named_property(env, value, "desktop", Number(env, static_cast<int>(result.progress)));
    napi_set_named_property(env, value, "desktopRevision", Number(env, result.revision));
    return value;
}

napi_value NativeFrontend::Write(napi_env env, napi_callback_info info)
{
    size_t argc = 1, length = 0;
    napi_value bytes{};
    void *data = nullptr;
    if (napi_get_cb_info(env, info, &argc, &bytes, nullptr, nullptr) != napi_ok || argc != 1 ||
        napi_get_arraybuffer_info(env, bytes, &data, &length) != napi_ok || !length)
        return Number(env, -EINVAL);
    return Number(env, terminal_.Write(data, length));
}

napi_value NativeFrontend::Resize(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value argv[2]{};
    int32_t rows = 0, columns = 0;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc != 2 ||
        napi_get_value_int32(env, argv[0], &rows) != napi_ok || rows <= 0 || rows > UINT16_MAX ||
        napi_get_value_int32(env, argv[1], &columns) != napi_ok || columns <= 0 || columns > UINT16_MAX)
        return Number(env, -EINVAL);
    if (management_.empty() || !terminal_.Running())
        return Number(env, -ENOTCONN);
    if (resizePending_.exchange(true))
        return Number(env, -EAGAIN);
    try {
        auto command = "winsize " + std::to_string(rows) + " " + std::to_string(columns);
        std::thread([directory = management_, command = std::move(command), this] {
            const int result = RequestShellManagement(directory, command);
            if (result)
                OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLConsole", "HVC resize failed errno=%{public}d", -result);
            resizePending_.store(false);
        }).detach();
    } catch (...) {
        resizePending_.store(false);
        return Number(env, -EAGAIN);
    }
    return Number(env, 0);
}

bool NativeFrontend::Running()
{
    return terminal_.Running();
}

int NativeFrontend::Stop()
{
    if (management_.empty() || !terminal_.Running())
        return -ENOTCONN;
    if (stopPending_.exchange(true))
        return -EAGAIN;
    stopError_.store(0);
    try {
        auto directory = management_;
        std::thread([directory = std::move(directory), this] {
            const int result = RequestShellManagement(directory, "poweroff");
            if (result) {
                stopError_.store(result);
                OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLConsole",
                    "Guest poweroff request failed errno=%{public}d", -result);
            }
            stopPending_.store(false);
        }).detach();
    } catch (...) {
        stopPending_.store(false);
        return -EAGAIN;
    }
    return 0;
}

int NativeFrontend::StopGuest()
{
    if (management_.empty() || !terminal_.Running())
        return -ENOTCONN;
    if (stopPending_.exchange(true))
        return -EAGAIN;
    stopError_.store(0);
    try {
        auto directory = management_;
        std::thread([directory = std::move(directory), this] {
            // Andarium's stop: the guest writes its storage back first, and
            // the host waits for it no longer than the console's own bound.
            // The halt follows whether or not the guest answered.
            std::string settled;
            const int sync = RequestShellManagement(directory, "sync", &settled);
            OH_LOG_Print(LOG_APP, sync ? LOG_WARN : LOG_INFO, 0, "UMLConsole",
                "guest storage %{public}s", sync ? "not confirmed before stop" : settled.c_str());
            const int result = RequestShellManagement(directory, "halt");
            if (result) {
                stopError_.store(result);
                OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLConsole",
                    "Guest halt request failed errno=%{public}d", -result);
            }
            stopPending_.store(false);
        }).detach();
    } catch (...) {
        stopPending_.store(false);
        return -EAGAIN;
    }
    return 0;
}

napi_value NativeFrontend::Present(napi_env env, napi_callback_info info)
{
    size_t argc = 5;
    napi_value argv[5]{};
    uint64_t surface = 0;
    int32_t width = 0, height = 0, rotation = 0;
    bool lossless = false, repaint = false;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc != 5 ||
        napi_get_value_bigint_uint64(env, argv[0], &surface, &lossless) != napi_ok || !lossless ||
        napi_get_value_int32(env, argv[1], &width) != napi_ok ||
        napi_get_value_int32(env, argv[2], &height) != napi_ok ||
        napi_get_value_int32(env, argv[3], &rotation) != napi_ok || rotation < 0 || rotation > 3 ||
        napi_get_value_bool(env, argv[4], &repaint) != napi_ok)
        return Number(env, -EINVAL);
    return Number(env, desktop_.Present(surface, width, height, static_cast<std::uint32_t>(rotation), repaint));
}

napi_value NativeFrontend::ResizeDisplay(napi_env env, napi_callback_info info)
{
    size_t argc = 3;
    napi_value argv[3]{};
    int32_t width = 0, height = 0;
    bool reconnect = false;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc != 3 ||
        napi_get_value_int32(env, argv[0], &width) != napi_ok || width <= 0 ||
        napi_get_value_int32(env, argv[1], &height) != napi_ok || height <= 0 ||
        napi_get_value_bool(env, argv[2], &reconnect) != napi_ok)
        return Number(env, -EINVAL);
    if (!terminal_.Running())
        return Number(env, -ENOTCONN);
    return Number(env, desktop_.RequestResize(width, height, reconnect));
}

napi_value NativeFrontend::Input(napi_env env, napi_callback_info info)
{
    size_t argc = 3;
    napi_value argv[3]{};
    int32_t action = -1, first = 0, second = 0;
    if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc != 3 ||
        napi_get_value_int32(env, argv[0], &action) != napi_ok || action < 0 ||
        action > static_cast<int>(uml::ohos::InputAction::TouchButton) ||
        napi_get_value_int32(env, argv[1], &first) != napi_ok ||
        napi_get_value_int32(env, argv[2], &second) != napi_ok)
        return Number(env, -EINVAL);
    return Number(env, desktop_.Input(static_cast<uml::ohos::InputAction>(action), first, second));
}

NativeFrontend &NativeFrontend::Self(napi_env env, napi_callback_info info)
{
    void *data = nullptr;
    napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data);
    return *static_cast<NativeFrontend *>(data);
}

void NativeFrontend::Export(napi_env env, napi_value exports, bool consoleControls)
{
    const napi_property_descriptor common[] = {
        {"read", nullptr, [](napi_env env, napi_callback_info info) {
            return Self(env, info).Read(env);
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"present", nullptr, [](napi_env env, napi_callback_info info) {
            return Self(env, info).Present(env, info);
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"presentedFrames", nullptr, [](napi_env env, napi_callback_info info) {
            return Number(env, static_cast<double>(Self(env, info).desktop_.PresentedFrames()));
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"resizeDisplay", nullptr, [](napi_env env, napi_callback_info info) {
            return Self(env, info).ResizeDisplay(env, info);
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"displayExtent", nullptr, [](napi_env env, napi_callback_info info) {
            const auto extent = Self(env, info).desktop_.PresentedExtent();
            return Number(env, (extent.width << 16) | extent.height);
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"input", nullptr, [](napi_env env, napi_callback_info info) {
            return Self(env, info).Input(env, info);
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"disconnect", nullptr, [](napi_env env, napi_callback_info info) {
            return Number(env, Self(env, info).terminal_.DisconnectInput());
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"running", nullptr, [](napi_env env, napi_callback_info info) {
            napi_value value{};
            napi_get_boolean(env, Self(env, info).Running(), &value);
            return value;
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"stop", nullptr, [](napi_env env, napi_callback_info info) {
            return Number(env, Self(env, info).Stop());
        }, nullptr, nullptr, nullptr, napi_default, this},
        {"stopGuest", nullptr, [](napi_env env, napi_callback_info info) {
            return Number(env, Self(env, info).StopGuest());
        }, nullptr, nullptr, nullptr, napi_default, this},
    };
    napi_define_properties(env, exports, sizeof(common) / sizeof(common[0]), common);
    if (consoleControls) {
        const napi_property_descriptor console[] = {
            {"write", nullptr, [](napi_env env, napi_callback_info info) {
                return Self(env, info).Write(env, info);
            }, nullptr, nullptr, nullptr, napi_default, this},
            {"resize", nullptr, [](napi_env env, napi_callback_info info) {
                return Self(env, info).Resize(env, info);
            }, nullptr, nullptr, nullptr, napi_default, this},
        };
        napi_define_properties(env, exports, sizeof(console) / sizeof(console[0]), console);
    }
}
