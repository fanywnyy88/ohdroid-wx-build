// SPDX-License-Identifier: GPL-2.0-or-later
#include "camera.hpp"

#include "camera_device.hpp"
#include "ohos_camera.hpp"

#include <hilog/log.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

namespace {

/* Platform IDs 0-7 are the console/GPU, the battery, the input devices,
 * vsock, the sound device and the GNSS receiver; the camera takes the next
 * one. */
constexpr int CameraPlatformId = 8;
std::atomic<UmlWorkerCameraState> cameraState {UML_WORKER_CAMERA_IDLE};

void reportCameraState(uml::camera::CameraState state) noexcept
{
    using State = uml::camera::CameraState;
    switch (state) {
    case State::idle:
    case State::streaming:
        cameraState.store(UML_WORKER_CAMERA_IDLE, std::memory_order_relaxed);
        break;
    case State::blockedInUse:
        cameraState.store(UML_WORKER_CAMERA_BLOCKED_IN_USE, std::memory_order_relaxed);
        break;
    case State::interrupted:
    case State::interruptedByMultitasking:
    case State::interruptedBySystemPressure:
        cameraState.store(UML_WORKER_CAMERA_INTERRUPTED, std::memory_order_relaxed);
        break;
    }
}

/* The App states the camera switch at the start, as Andarium's boot request
 * carries it: live only while the switch is on, blocked otherwise (black
 * frames and a lens cover, no capture session). */
uml::camera::CameraMode cameraMode()
{
    const char *mode = std::getenv("OHDROID_CAMERA");
    return mode != nullptr && std::string_view(mode) == "live" ?
        uml::camera::CameraMode::live : uml::camera::CameraMode::blocked;
}

} // namespace

UmlWorkerCameraState uml::ohos::CameraService::state() noexcept
{
    return cameraState.load(std::memory_order_relaxed);
}

/* The OHOS Camera Kit source describes the back and front camera this Pad
 * has; the image's bf-small layout (runtime/session/worker_camera.h) states
 * the same cameras to the guest. */
int uml::ohos::CameraService::start(const char *cacheDir)
{
    reportCameraState(uml::camera::CameraState::idle);
    try {
        std::shared_ptr<uml::platform::Camera> host =
            uml::platform::makeOhosCamera(cacheDir != nullptr ? cacheDir : "");
        uml::camera::CameraDeviceOptions options {};
        options.mode = cameraMode();
        options.onState = reportCameraState;
        options.onStillFailure = [](const uml::platform::CameraStillFailure &failure) {
            const std::string stage(uml::platform::stillStageName(failure.stage));
            OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLCamera",
                "still_failure stage=%{public}s camera=%{public}u asked=%{public}ux%{public}u "
                "resolved=%{public}ux%{public}u encoded=%{public}ux%{public}u error=%{public}d",
                stage.c_str(), failure.camera, failure.askedWidth, failure.askedHeight,
                failure.resolvedWidth, failure.resolvedHeight, failure.encodedWidth,
                failure.encodedHeight, failure.errorCode);
        };
        options.onCheckpoint = [](uml::camera::CameraCheckpoint checkpoint) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLCamera", "checkpoint=%{public}d",
                static_cast<int>(checkpoint));
        };
        // What the guest asks of a camera's picture and light, as it reaches
        // the host: the ROTATE_AND_CROP setting (0 none, 1 to 3 the quarter
        // turns, 4 automatic) with the degrees the device applies, and the
        // torch and the still's flash.
        options.onRotateAndCrop = [](std::uint32_t camera, std::uint32_t setting, std::uint32_t degrees) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLCamera",
                "rotate_and_crop camera=%{public}u setting=%{public}u degrees=%{public}u", camera, setting,
                degrees);
        };
        options.onFlash = [](std::uint32_t camera, bool torch, uml::platform::CameraFlashMode flash) {
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLCamera",
                "light camera=%{public}u torch=%{public}d flash=%{public}d", camera, torch ? 1 : 0,
                static_cast<int>(flash));
        };
        return backend_.start(cacheDir, uml::camera::cameraDeviceId,
            [host, options](int) {
                return std::make_unique<uml::camera::VirtioCameraDevice>(host, options);
            }, CameraPlatformId);
    } catch (const std::system_error &error) {
        return error.code().value();
    }
}
