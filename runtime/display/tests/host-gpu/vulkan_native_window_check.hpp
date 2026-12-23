// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

enum class VulkanWindowProbeMode : std::int32_t { Direct, Linear, Copy, Export, Allocate };

int CheckVulkanNativeWindow(std::uint64_t surfaceId, VulkanWindowProbeMode mode);
