// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <memory>

namespace uml::virtio { class VhostUserDevice; }

namespace uml::ohos {

enum class InputDevice { Keyboard, Mouse, Touch, Touchscreen, SystemKeys };
std::unique_ptr<uml::virtio::VhostUserDevice> makeVirtioInput(InputDevice type, int source,
    std::uint32_t width = 0, std::uint32_t height = 0);

} // namespace uml::ohos
