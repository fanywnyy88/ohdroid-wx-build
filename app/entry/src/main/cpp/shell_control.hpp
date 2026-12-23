// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "shell_launch.hpp"

#include <cstdint>
#include <string_view>

int StartUmlShell(std::string_view cacheDir, ShellMode mode, std::string_view filesDir,
    int seed, std::uint64_t seedOffset = 0, std::uint64_t seedLength = 0);
int WriteUmlShell(std::string_view input);
