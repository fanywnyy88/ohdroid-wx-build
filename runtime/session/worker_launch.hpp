// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "uml_shell.h"
#include "worker_report.hpp"

inline constexpr std::uint32_t WorkerLaunchVersion = 3;
extern "C" void UmlWorkerRun(const struct WorkerLaunchRequest *request);
inline constexpr char WorkerLaunchEntry[] = "UmlWorkerRun";

/* All descriptors and strings are borrowed by the worker for the duration of
 * the call. The launcher owns the asynchronous request and its copies.
 * Absent descriptors must be -1. Results are written to report_fd if present.
 */
struct WorkerLaunchRequest {
    std::uint32_t version = WorkerLaunchVersion;
    std::uint32_t size = sizeof(WorkerLaunchRequest);
    uml_ohos_shell_args session = [] {
        uml_ohos_shell_args args{};
        args.abi_version = UML_OHOS_SHELL_ABI_VERSION;
        // Products that do not model an audio preference keep the device.
        args.enable_audio = 1;
        args.kernel_fd = args.console_fd = args.initramfs_fd = -1;
        args.scanout_fd = args.scanout_notify_fd = args.keyboard_fd = args.mouse_fd = -1;
        args.touch_fd = -1;
        args.cpu_count = 0;
        args.control_fd = -1;
        for (int &fd : args.share_fds)
            fd = -1;
        args.guest_memory_bytes = 512ULL << 20;
        return args;
    }();
    int report_fd = -1;
    const char *disk_directory = nullptr;
    const char *disk_name = nullptr;
    ShellMedia disk_seed{};
    std::uint64_t disk_size = 0;
    // Grow the GPT of an existing single-partition ext4 disk of this size.
    // The guest grows the mounted filesystem on its next boot.
    std::uint64_t legacy_disk_size = 0;
    const char *grow_filesystem_arg = nullptr;
};
