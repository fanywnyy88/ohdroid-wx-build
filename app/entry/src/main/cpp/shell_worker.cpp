// SPDX-License-Identifier: GPL-2.0-or-later
#include "worker_run.hpp"
#include "disk_image.hpp"
#include "shell_launch.hpp"

#include <hilog/log.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <unistd.h>

namespace {

int RunShell(const AppShellRequest &request, uml_ohos_shell_result &result)
{
    const int console = request.console_fd;
    if (console < 3 || request.disk_seed.fd < 3 || console == request.disk_seed.fd ||
        !request.cache_dir || request.cache_dir[0] != '/' || !request.files_dir ||
        request.mode != ShellMode::Alpine)
        return EINVAL;
    const char *cacheDir = request.cache_dir;
    const char *filesDir = request.files_dir;
    if (filesDir[0] != '/' || std::strpbrk(filesDir, ",: \t\n\r"))
        return EINVAL;
    const int seed = request.disk_seed.fd;
    if (seed < 3 || seed == console)
        return EINVAL;

    DiskImage disk;
    const int prepared = disk.Prepare(filesDir, "uml-alpine.img", seed,
        request.disk_seed.offset, request.disk_seed.length, 256ULL << 20);
    OH_LOG_Print(LOG_APP, prepared ? LOG_ERROR : LOG_INFO, 0, "UMLDisk",
        "disk_prepare pid=%{public}d errno=%{public}d", getpid(), prepared);
    if (prepared)
        return prepared;

    auto args = WorkerLaunchRequest{}.session;
    args.console_fd = console;
    args.initramfs_fd = -1;
    args.initramfs_offset = 0;
    args.initramfs_length = 0;
    args.cache_dir = cacheDir;
    args.disk_path = disk.path.c_str();
    args.hvc_console = 1;
    args.enable_network = 1;
    uml_ohos_shell_diagnostics diagnostics{};
    args.diagnostics = &diagnostics;

    std::vector<std::string> guestArguments = {
        "ip=dhcp", "root=/dev/ubda1", "rootfstype=ext4",
        "init=/usr/local/sbin/uml-init", "rw",
    };
    std::vector<const char *> tokens;
    tokens.reserve(guestArguments.size());
    for (const auto &argument : guestArguments)
        tokens.push_back(argument.c_str());
    args.guest_arg_count = tokens.size();
    args.guest_args = tokens.data();
    return RunWorkerKernel(args, result);
}

} // namespace

extern "C" __attribute__((visibility("default"))) void UmlAppShellRun(const AppShellRequest *request)
{
    if (!request || request->size != sizeof(*request))
        return;
    uml_ohos_shell_result result{.entry_result = -1};
    int error;
    try {
        error = RunShell(*request, result);
    } catch (const std::bad_alloc &) {
        error = ENOMEM;
    }
    ReportWorkerResult(-1, false, error, result);
}
