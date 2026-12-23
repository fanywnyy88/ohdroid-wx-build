// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_frontend.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <iterator>
#include <memory>
#include <new>
#include <sys/stat.h>
#include <vector>

namespace {

constexpr std::uint32_t DisplayWidth = 800;
constexpr std::uint32_t DisplayHeight = 500;

[[clang::no_destroy]] NativeFrontend frontend;

int CopySystemDisk(const std::string &path, int source, const ShellMedia &media)
{
    struct stat status{};
    if (fstat(source, &status) != 0)
        return -errno;
    if (!S_ISREG(status.st_mode) || status.st_size < 0 ||
        media.offset > static_cast<std::uint64_t>(status.st_size) ||
        media.length > static_cast<std::uint64_t>(status.st_size) - media.offset)
        return -EINVAL;
    if (lstat(path.c_str(), &status) == 0 && S_ISREG(status.st_mode) &&
        static_cast<std::uint64_t>(status.st_size) == media.length)
        return 0;

    std::vector<unsigned char> buffer(1U << 20);
    std::string temporary = path + ".XXXXXX";
    const int out = mkstemp(temporary.data());
    if (out < 0)
        return -errno;

    int error = 0;
    for (std::uint64_t done = 0; done < media.length && !error;) {
        const auto count = std::min<std::uint64_t>(buffer.size(), media.length - done);
        ssize_t len;
        do {
            len = pread(source, buffer.data(), count, static_cast<off_t>(media.offset + done));
        } while (len < 0 && errno == EINTR);
        if (len <= 0) {
            error = len < 0 ? errno : EIO;
            break;
        }
        std::size_t written = 0;
        while (written < static_cast<std::size_t>(len)) {
            const ssize_t n = write(out, buffer.data() + written, static_cast<std::size_t>(len) - written);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0) {
                error = n < 0 ? errno : EIO;
                break;
            }
            written += static_cast<std::size_t>(n);
        }
        done += static_cast<std::uint64_t>(len);
    }
    if (!error && (fchmod(out, S_IRUSR) != 0 || fsync(out) != 0))
        error = errno;
    if (close(out) != 0 && !error)
        error = errno;
    if (!error && rename(temporary.c_str(), path.c_str()) != 0)
        error = errno;
    if (error)
        (void)unlink(temporary.c_str());
    return -error;
}

struct Provision {
    DesktopFd source;
    ShellMedia media;
    std::string path;
    napi_async_work job{};
    napi_deferred deferred{};
    int result = -EIO;
};

int QueueProvision(napi_env env, napi_callback_info info, napi_deferred deferred)
{
    size_t argc = 4;
    napi_value args[4]{};
    auto work = std::make_unique<Provision>();
    if (napi_get_cb_info(env, info, &argc, args, nullptr, nullptr) != napi_ok || argc != 4 ||
        !GetPath(env, args[0], work->path) || !GetMedia(env, args + 1, work->media))
        return -EINVAL;
    work->source.reset(fcntl(work->media.fd, F_DUPFD_CLOEXEC, 3));
    if (work->source.get() < 0)
        return -errno;
    work->deferred = deferred;
    napi_value name{};
    napi_create_string_utf8(env, "HongyunSystemDisk", NAPI_AUTO_LENGTH, &name);
    const auto execute = [](napi_env, void *data) {
        auto &job = *static_cast<Provision *>(data);
        try {
            job.result = CopySystemDisk(job.path, job.source.get(), job.media);
        } catch (const std::bad_alloc &) {
            job.result = -ENOMEM;
        }
    };
    const auto complete = [](napi_env env, napi_status status, void *data) {
        std::unique_ptr<Provision> job(static_cast<Provision *>(data));
        napi_resolve_deferred(env, job->deferred, Number(env, status == napi_ok ? job->result : -ECANCELED));
        napi_delete_async_work(env, job->job);
    };
    if (napi_create_async_work(env, nullptr, name, execute, complete, work.get(), &work->job) != napi_ok)
        return -ENOMEM;
    if (napi_queue_async_work(env, work->job) != napi_ok) {
        napi_delete_async_work(env, work->job);
        return -EAGAIN;
    }
    work.release();
    return 0;
}

napi_value ProvisionSystem(napi_env env, napi_callback_info info)
{
    napi_deferred deferred{};
    napi_value promise{};
    if (napi_create_promise(env, &deferred, &promise) != napi_ok)
        return nullptr;
    try {
        if (const int error = QueueProvision(env, info, deferred))
            napi_resolve_deferred(env, deferred, Number(env, error));
    } catch (const std::bad_alloc &) {
        napi_resolve_deferred(env, deferred, Number(env, -ENOMEM));
    }
    return promise;
}

napi_value Start(napi_env env, napi_callback_info info)
{
    napi_value args[11]{};
    size_t argc = std::size(args);
    ShellMedia ramdisk{}, seed{};
    std::int64_t stateSize = 0;
    try {
        std::string cache, files, system;
        std::uint32_t count = 0;
        if (napi_get_cb_info(env, info, &argc, args, nullptr, nullptr) != napi_ok || argc != std::size(args) ||
            !GetPath(env, args[0], cache) || !GetPath(env, args[1], files) || !GetPath(env, args[2], system) ||
            napi_get_value_int64(env, args[3], &stateSize) != napi_ok || stateSize <= 0 ||
            !GetMedia(env, args + 4, ramdisk) || !GetMedia(env, args + 7, seed) ||
            napi_get_array_length(env, args[10], &count) != napi_ok || !count || count > UML_OHOS_MAX_GUEST_ARGS)
            return Number(env, -EINVAL);
        std::vector<std::string> arguments(count);
        std::vector<const char *> guestArgs(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            napi_value element{};
            size_t length = 0;
            auto &argument = arguments[i];
            if (napi_get_element(env, args[10], i, &element) != napi_ok ||
                napi_get_value_string_utf8(env, element, nullptr, 0, &length) != napi_ok || !length)
                return Number(env, -EINVAL);
            argument.resize(length + 1);
            if (napi_get_value_string_utf8(env, element, argument.data(), argument.size(), &length) != napi_ok)
                return Number(env, -EINVAL);
            argument.resize(length);
            if (argument.find('\0') != std::string::npos)
                return Number(env, -EINVAL);
            guestArgs[i] = argument.c_str();
        }
        return Number(env, frontend.Start(cache, true, DisplayWidth, DisplayHeight, 4,
            [&](const FrontendChannels &channels, int &console, int &control) {
                auto request = channels.Request();
                request.disk_directory = files.c_str();
                request.disk_name = "hongyun-state.img";
                request.disk_seed = seed;
                request.disk_size = static_cast<std::uint64_t>(stateSize);
                auto &session = request.session;
                session.readonly_disk_path = system.c_str();
                session.initramfs_fd = ramdisk.fd;
                session.initramfs_offset = ramdisk.offset;
                session.initramfs_length = ramdisk.length;
                session.guest_memory_bytes = 4ULL << 30;
                session.enable_network = 1;
                session.enable_audio = 0;
                session.guest_args = guestArgs.data();
                session.guest_arg_count = count;
                return LaunchWorkerThread(request, console, control);
            }));
    } catch (const std::bad_alloc &) {
        return Number(env, -ENOMEM);
    }
}

napi_value Init(napi_env env, napi_value exports)
{
    frontend.Export(env, exports, true);
    const napi_property_descriptor properties[] = {
        {"start", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"provisionSystem", nullptr, ProvisionSystem, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, std::size(properties), properties);
    return exports;
}

napi_module module = {1, 0, nullptr, Init, "hongyun_terminal", nullptr, {0}};

} // namespace

extern "C" __attribute__((constructor)) void RegisterHongyunTerminal()
{
    napi_module_register(&module);
}
