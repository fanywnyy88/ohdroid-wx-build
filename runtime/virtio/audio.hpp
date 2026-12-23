// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <memory>

namespace uml::audio {
class CaptureSource;
}

namespace uml::virtio {
class VhostUserDevice;
}

namespace uml::ohos {

/* The Virtio sound device (ID 25) whose output is the OHOS audio renderer. */
std::unique_ptr<uml::virtio::VhostUserDevice> makeVirtioSound();

/* The guest's microphone: the OHOS audio capturer, silent until access is
 * granted and while no recording application holds it. */
std::unique_ptr<uml::audio::CaptureSource> makeOhosCaptureSource();

} // namespace uml::ohos
