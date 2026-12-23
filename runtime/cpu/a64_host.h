// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "cpu/host_capabilities.hpp"

namespace uml::ohos {

// Returns the immutable profile shared by instruction selection and the
// guest's ID registers and auxv. Null means the engine cannot run here.
[[nodiscard]] const cpu::HostCapabilities *a64_host_capabilities() noexcept;

} // namespace uml::ohos
