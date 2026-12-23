// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "session/worker_report.hpp"

#include <cstdint>
#include <string_view>

enum class ShellMode {
    Alpine,
};

struct AppShellRequest {
    std::uint32_t size = sizeof(AppShellRequest);
    ShellMode mode = ShellMode::Alpine;
    ShellMedia disk_seed{};
    const char *cache_dir = nullptr;
    const char *files_dir = nullptr;
    int console_fd = -1;
};

extern "C" void UmlAppShellRun(const AppShellRequest *request);

// The development app's Alpine terminal route.
int LaunchShellThread(std::string_view cacheDir, ShellMode mode,
    std::string_view filesDir, ShellMedia seed, int &console);
