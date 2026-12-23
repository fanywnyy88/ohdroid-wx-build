// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <camera.hpp>

#include <memory>
#include <string>

namespace uml::platform {

// The host's cameras through the OHOS Camera Kit NDK: discovery needs no
// permission; opening a capture session does. A host with no camera yields a
// Camera that lists none, so the guest gets no camera device. With
// OHDROID_CAMERA_DUMP set, one preview buffer and one still are written to
// `dumpDirectory` for diagnosis.
[[nodiscard]] std::unique_ptr<Camera> makeOhosCamera(std::string dumpDirectory);

} // namespace uml::platform
