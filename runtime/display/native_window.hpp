// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace uml::ohos {

// Presents a tightly packed BGRA frame with its aspect ratio preserved.
// Returns a positive errno on failure.
int PresentCpuFrame(std::uint64_t surfaceId, int width, int height,
    const std::uint32_t *pixels, int sourceWidth, int sourceHeight);

} // namespace uml::ohos
