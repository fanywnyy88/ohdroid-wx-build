// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

inline constexpr int ShellReportVersion = 5;

struct ShellMedia {
    int fd{-1};
    std::uint64_t offset{};
    std::uint64_t length{};
};

struct ShellExitReport {
    std::int32_t version;
    std::int32_t error;
    std::int32_t entry;
    std::int32_t shutdown;
    char stage[48];
};
