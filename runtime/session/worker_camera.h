/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Android camera layout the worker's OHOS camera source describes: the
 * back and front camera, preview formats up to 1080p and JPEG stills within
 * the small tier (12 MP back, 3 MP front), without flash, manual control, RAW
 * or concurrent streaming (runtime/virtio/ohos_camera.cpp). Android's init
 * imports the argument as ro.boot.product.vendor.sku, starts its lazy camera
 * provider only for a layout it carries, and selects that layout's media
 * profiles (android/lineage-24/overlay/camera/generated). */
#pragma once

#define UML_WORKER_CAMERA_LAYOUT_ARGUMENT \
    "androidboot.product.vendor.sku=bf-small"

/* State reported to the host UI. These values are independent of the
 * upstream Virtio device's private C++ enum. */
enum UmlWorkerCameraState {
    UML_WORKER_CAMERA_IDLE = 0,
    UML_WORKER_CAMERA_BLOCKED_IN_USE = 1,
    UML_WORKER_CAMERA_INTERRUPTED = 2,
};

#ifdef __cplusplus
extern "C" {
#endif
int UmlWorkerGetCameraState(void);
#ifdef __cplusplus
}
#endif
