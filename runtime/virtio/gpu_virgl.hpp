// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "display/frame_channel.hpp"

#include <memory>

namespace uml::virtio {
class VhostUserDevice;
}

namespace uml::ohos {
std::unique_ptr<uml::virtio::VhostUserDevice> makeVirtioGpuVirgl(
    const char *cacheDir, int pixels, int notifications, ScanoutExtent extent, std::uint32_t displayDpi);
}
