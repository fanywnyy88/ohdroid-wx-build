// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "backend.hpp"
#include "session/worker_camera.h"

namespace uml::ohos {

/* The Virtio camera (device 65533): the host's cameras reach the guest as V4L2
 * capture nodes, which its camera provider reads. */
class CameraService final {
public:
    int start(const char *cacheDir);
    static UmlWorkerCameraState state() noexcept;

    const std::string &argument() const noexcept { return backend_.argument(); }

private:
    VirtioBackend backend_;
};

} // namespace uml::ohos
