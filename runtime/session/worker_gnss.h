/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The App's side of the guest's virtio-gnss receiver, over the worker's
 * in-process endpoint. The App reports the device's fixes while its location
 * switch is on; the guest's driver hears nothing until Android opens the
 * receiver, and the power hook says when that is. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UML_WORKER_GNSS_FIX_VERSION 1u

struct UmlWorkerGnssFix {
    uint32_t version;
    uint32_t size;
    /* UTC in nanoseconds since 1970-01-01. */
    int64_t utc_ns;
    /* WGS 84, in degrees. */
    double latitude;
    double longitude;
    /* The fields below are NaN when the host does not know them. */
    double altitude;
    double horizontal_accuracy;
    double vertical_accuracy;
    double speed;
    double course;
    /* The position is coarse (Android would say "approximate location"). */
    uint32_t approximate;
    uint32_t reserved;
};

/* The hook runs on the worker's device thread and must return quickly. */
typedef void (*UmlWorkerGnssPowerHook)(int powered, void *context);

/* 0, or a negative errno; ENODEV before the worker's GNSS service starts. */
int UmlWorkerGnssReport(const struct UmlWorkerGnssFix *fix);
int UmlWorkerGnssClear(void);
/* 1 while the guest has the receiver powered, else 0 (or a negative errno). */
int UmlWorkerGnssPowered(void);
void UmlWorkerGnssSetPowerHook(UmlWorkerGnssPowerHook hook, void *context);

#ifdef __cplusplus
}
#endif
