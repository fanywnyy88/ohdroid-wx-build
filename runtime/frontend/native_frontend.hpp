// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "desktop_session.hpp"
#include "terminal_stream.hpp"
#include "worker_launch.hpp"

#include <napi/native_api.h>

#include <atomic>
#include <functional>
#include <string>

struct FrontendChannels {
    const std::string &directory;
    int result;
    int frame;
    int notify;
    int keyboard;
    int mouse;
    int touch;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t cpuCount;

    WorkerLaunchRequest Request() const;
};

class NativeFrontend {
public:
    explicit NativeFrontend(TerminalMarkers markers = {}) : terminal_(std::move(markers)) {}

    // launch returns a thread ID or a negative host errno and hands over the
    // host ends of the console and optional control stream on success.
    int Start(const std::string &cache, bool graphics, std::uint32_t width, std::uint32_t height,
        std::uint32_t cpuCount,
        const std::function<int(const FrontendChannels &, int &console, int &control)> &launch);

    int ControlFd() const { return control_.get(); }
    // True while a worker session holds the console. A pure query: it neither
    // drains console output nor consumes the worker-exit edge, so callers may
    // probe the session without disturbing the read() pump.
    bool Running();
    // Asks the guest kernel to power off through the management console. The
    // request runs off the UI thread and the guest exits asynchronously; the
    // caller observes the existing read().exited edge. An asynchronous
    // request failure is reported once through read().stopError.
    int Stop();
    // The stop Andarium performs: the guest writes its storage back through
    // the management console (bounded by the console's four-second wait),
    // then is halted. A guest that cannot answer is halted anyway; the caller
    // observes the existing read().exited edge.
    int StopGuest();
    void Export(napi_env env, napi_value exports, bool consoleControls);

private:
    static NativeFrontend &Self(napi_env env, napi_callback_info info);
    napi_value Read(napi_env env);
    napi_value Write(napi_env env, napi_callback_info info);
    napi_value Resize(napi_env env, napi_callback_info info);
    napi_value Present(napi_env env, napi_callback_info info);
    napi_value ResizeDisplay(napi_env env, napi_callback_info info);
    napi_value Input(napi_env env, napi_callback_info info);

    TerminalStream terminal_;
    DesktopSession desktop_;
    std::mutex launchMutex_;
    std::string management_;
    DesktopFd control_;
    std::atomic_bool resizePending_{};
    std::atomic_bool stopPending_{};
    std::atomic_int stopError_{};
};

void ExportDesktopIme(napi_env env, napi_value exports);
napi_value Number(napi_env env, int value);
bool GetPath(napi_env env, napi_value value, std::string &path);
bool GetMedia(napi_env env, const napi_value *values, ShellMedia &media);
