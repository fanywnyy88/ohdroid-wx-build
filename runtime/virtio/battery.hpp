// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "backend.hpp"

#include <string>

namespace uml::ohos {

/* The guest's Kernarium host battery (Virtio device 65535, the local
 * experimental ID). The guest driver polls the device every five seconds and
 * exposes the answer through the power-supply class, which Android's Health
 * HAL reads. The host state comes from OHOS's BatteryInfo C interface. */
class BatteryService final {
public:
    int start(const char *cacheDir);

    const std::string &argument() const noexcept { return backend_.argument(); }

private:
    VirtioBackend backend_;
};

} // namespace uml::ohos
