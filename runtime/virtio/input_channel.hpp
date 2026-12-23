// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace uml::ohos {

// One host report per SOCK_SEQPACKET datagram on the keyboard, mouse or
// absolute-touch channel. MotionAbs carries the guest pixel coordinate in
// first/second; the touch device clamps it to its advertised axis range.
enum class InputAction : std::uint32_t { Key, Motion, Wheel, Button, ReleaseAll, MotionAbs, TouchButton };

struct InputReport {
    InputAction action;
    std::int32_t first;
    std::int32_t second;
};
static_assert(sizeof(InputReport) == 12);

} // namespace uml::ohos
