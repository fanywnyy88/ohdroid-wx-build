// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <memory>

namespace uml::virtio {
class VhostUserDevice;
}

namespace uml::ohos {
std::unique_ptr<uml::virtio::VhostUserDevice> makeNativeBufferProbeGpu(
    const char *cacheDir, int pixels, int notifications);
}
