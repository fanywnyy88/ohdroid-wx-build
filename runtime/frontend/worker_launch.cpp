// SPDX-License-Identifier: GPL-2.0-or-later
#include "worker_launch.hpp"

#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <future>
#include <hilog/log.h>
#include <memory>
#include <cstring>
#include <pthread.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

extern "C" __attribute__((visibility("default"))) const char UmlLauncherContract[] =
    "UML_LAUNCH_SHA256=" UML_LAUNCH_CONTRACT;

namespace {

class Fd {
public:
    ~Fd() { if (value >= 0) close(value); }
    int value = -1;
};

struct SocketPair {
    Fd host, guest;

    int open()
    {
        int fds[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0)
            return -errno;
        host.value = fds[0];
        guest.value = fds[1];
        return 0;
    }

    int take_host() { return std::exchange(host.value, -1); }
};

struct Launch {
    WorkerLaunchRequest request;
    uml_ohos_shell_diagnostics diagnostics{};
    std::string cache, work, disk, readonly_disk, scratch_disk, files, name, grow_arg;
    std::vector<std::string> arguments;
    std::vector<const char *> argument_ptrs;
    std::vector<int> descriptors;

    ~Launch()
    {
        for (const int fd : descriptors)
            close(fd);
    }

    int copy(const WorkerLaunchRequest &source)
    {
        request = source;
        auto &session = request.session;
        const auto copy_string = [](const char *&value, std::string &storage) {
            if (value) {
                storage = value;
                value = storage.c_str();
            }
        };
        copy_string(session.cache_dir, cache);
        copy_string(session.management_dir, work);
        copy_string(session.disk_path, disk);
        copy_string(session.readonly_disk_path, readonly_disk);
        if (session.diagnostics) {
            diagnostics = *session.diagnostics;
            copy_string(diagnostics.scratch_disk_path, scratch_disk);
            session.diagnostics = &diagnostics;
        }
        copy_string(request.disk_directory, files);
        copy_string(request.disk_name, name);
        copy_string(request.grow_filesystem_arg, grow_arg);
        if (session.guest_arg_count > UML_OHOS_MAX_GUEST_ARGS ||
            (session.guest_arg_count && !session.guest_args))
            return -EINVAL;
        arguments.reserve(session.guest_arg_count);
        for (std::uint32_t i = 0; i < session.guest_arg_count; ++i) {
            if (!session.guest_args[i] || strnlen(session.guest_args[i], UML_OHOS_MAX_GUEST_ARG_BYTES)
                    == UML_OHOS_MAX_GUEST_ARG_BYTES)
                return -EINVAL;
            arguments.emplace_back(session.guest_args[i]);
        }
        argument_ptrs.reserve(arguments.size());
        for (const auto &value : arguments)
            argument_ptrs.push_back(value.c_str());
        session.guest_args = argument_ptrs.data();

        int *const descriptors_to_copy[] = {
            &session.console_fd, &session.initramfs_fd, &request.report_fd, &request.disk_seed.fd,
            &session.scanout_fd, &session.scanout_notify_fd, &session.keyboard_fd, &session.mouse_fd,
            &session.touch_fd, &session.share_fds[0], &session.share_fds[1], &session.control_fd,
        };
        descriptors.reserve(std::size(descriptors_to_copy));
        for (int *const descriptor : descriptors_to_copy) {
            if (*descriptor < 0)
                continue;
            const int fd = fcntl(*descriptor, F_DUPFD_CLOEXEC, 3);
            if (fd < 0)
                return -errno;
            descriptors.push_back(fd);
            *descriptor = fd;
        }
        return 0;
    }
};

} // namespace

int LaunchWorkerThread(const WorkerLaunchRequest &source, int &console, int &control)
{
    if (source.version != WorkerLaunchVersion || source.size != sizeof(source))
        return -EINVAL;
    void *const handle = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
    if (!handle)
        return -ENOENT;
    using Entry = decltype(&UmlWorkerRun);
    const auto invoke = reinterpret_cast<Entry>(dlsym(handle, WorkerLaunchEntry));
    const auto *contract = static_cast<const char *>(dlsym(handle, "UmlWorkerLaunchContract"));
    const bool matched = contract && std::strcmp(UmlLauncherContract, contract) == 0;
    dlclose(handle);
    if (!invoke || !matched)
        return -ENOEXEC;

    try {
        SocketPair terminal, relay;
        if (const int error = terminal.open())
            return error;
        if (source.session.control_port) {
            if (const int error = relay.open())
                return error;
        }

        auto state = std::make_unique<Launch>();
        auto inputs = source;
        inputs.session.console_fd = terminal.guest.value;
        inputs.session.control_fd = relay.guest.value;
        if (const int error = state->copy(inputs))
            return error;

        std::promise<int> started;
        auto id = started.get_future();
        std::thread([state = std::move(state), started = std::move(started), invoke]() mutable {
            pthread_setname_np(pthread_self(), "uml-launcher");
            const int tid = gettid();
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLShell", "thread_start pid=%{public}d tid=%{public}d",
                getpid(), tid);
            started.set_value(tid);
            invoke(&state->request);
            state.reset();
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLShell", "thread_exit pid=%{public}d tid=%{public}d",
                getpid(), tid);
        }).detach();
        const int tid = id.get();
        console = terminal.take_host();
        control = relay.take_host();
        return tid;
    } catch (const std::bad_alloc &) {
        return -ENOMEM;
    } catch (const std::system_error &error) {
        return -error.code().value();
    }
}
