// SPDX-License-Identifier: GPL-2.0-or-later
#include "shell_launch.hpp"

#include <array>
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <future>
#include <hilog/log.h>
#include <memory>
#include <pthread.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

struct ShellArguments {
    std::string cache;
    std::string files;
    AppShellRequest request;

    ~ShellArguments()
    {
        for (const int fd : descriptors())
            if (fd >= 0)
                close(fd);
    }

    std::array<int, 2> descriptors() const
    {
        return {request.disk_seed.fd, request.console_fd};
    }
};

int ResolveEntry(const char *library, const char *symbol, void *&entry)
{
    // Keep the runtime's signal dispatcher executable for late deliveries.
    void *handle = dlopen(library, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
    if (!handle) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLShell", "cannot load %{public}s: %{public}s",
            library, dlerror());
        return -ENOENT;
    }
    entry = dlsym(handle, symbol);
    dlclose(handle);
    return entry ? 0 : -ENOEXEC;
}

template<class State, class Function>
int LaunchThread(std::unique_ptr<State> state, Function invoke)
{
    std::promise<int> started;
    auto id = started.get_future();
    std::thread([state = std::move(state), started = std::move(started), invoke]() mutable {
        pthread_setname_np(pthread_self(), "uml-launcher");
        const int tid = gettid();
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLShell", "thread_start pid=%{public}d tid=%{public}d",
            getpid(), tid);
        started.set_value(tid);
        invoke(*state);
        state.reset();
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLShell", "thread_exit pid=%{public}d tid=%{public}d",
            getpid(), tid);
    }).detach();
    return id.get();
}

} // namespace

int LaunchShellThread(std::string_view cacheDir, ShellMode mode,
    std::string_view filesDir, ShellMedia seed, int &console)
{
    void *entryPoint;
    if (const int error = ResolveEntry("libuml_shell_worker.so", "UmlAppShellRun", entryPoint))
        return error;
    const auto invoke = reinterpret_cast<decltype(&UmlAppShellRun)>(entryPoint);

    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) < 0)
        return -errno;

    int tid;
    try {
        auto state = std::make_unique<ShellArguments>();
        state->cache = cacheDir;
        state->files = filesDir;
        auto &request = state->request;
        request.mode = mode;
        request.cache_dir = state->cache.c_str();
        request.files_dir = state->files.c_str();
        request.disk_seed.offset = seed.offset;
        request.disk_seed.length = seed.length;

        const int source[] = {seed.fd, pair[1]};
        int *const destination[] = {&request.disk_seed.fd, &request.console_fd};
        for (std::size_t i = 0; i < std::size(source); ++i) {
            if (source[i] < 0)
                continue;
            *destination[i] = fcntl(source[i], F_DUPFD_CLOEXEC, 3);
            if (*destination[i] < 0) {
                const int error = errno;
                close(pair[0]);
                close(pair[1]);
                return -error;
            }
        }
        tid = LaunchThread(std::move(state), [invoke](const ShellArguments &copy) { invoke(&copy.request); });
    } catch (const std::bad_alloc &) {
        tid = -ENOMEM;
    } catch (const std::system_error &error) {
        tid = -error.code().value();
    }
    close(pair[1]);
    if (tid < 0) {
        close(pair[0]);
        return tid;
    }
    console = pair[0];
    return tid;
}
