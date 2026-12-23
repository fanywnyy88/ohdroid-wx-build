// SPDX-License-Identifier: GPL-2.0-or-later
#include "gnss.hpp"

#include "endpoint.hpp"
#include "session/worker_gnss.h"
#include "virtio_gnss_device.hpp"

#include <cerrno>
#include <cmath>
#include <mutex>
#include <new>
#include <system_error>

namespace {

std::mutex gnssLock;
std::shared_ptr<uml::gnss::Endpoint> activeEndpoint;

std::mutex hookLock;
UmlWorkerGnssPowerHook powerHook = nullptr;
void *powerContext = nullptr;

} // namespace

int uml::ohos::GnssService::start(const char *cacheDir)
{
    try {
        endpoint_ = std::make_shared<gnss::Endpoint>();
        constexpr unsigned virtioGnssId = 65534;
        /* The console/GPU takes platform ID 0, the battery 1, the input
         * devices 2-4, vsock 5 and the sound device 6, so the GNSS receiver
         * takes the next one. Two devices may not share an ID: the guest
         * registers one platform device per ID. */
        constexpr int platformId = 7;
        const int error = backend_.start(cacheDir, virtioGnssId, [endpoint = endpoint_](int) {
            return std::make_unique<gnss::VirtioGnssDevice>(endpoint);
        }, platformId);
        if (error)
            return error;
        endpoint_->setPowerObserver([](bool powered) {
            UmlWorkerGnssPowerHook hook;
            void *context;
            {
                const std::lock_guard lock(hookLock);
                hook = powerHook;
                context = powerContext;
            }
            if (hook)
                hook(powered ? 1 : 0, context);
        });
        const std::lock_guard lock(gnssLock);
        activeEndpoint = endpoint_;
        return 0;
    } catch (const std::system_error &error) {
        return error.code().value();
    }
}

uml::ohos::GnssService::~GnssService()
{
    if (!endpoint_)
        return;
    {
        const std::lock_guard lock(gnssLock);
        if (activeEndpoint == endpoint_)
            activeEndpoint.reset();
    }
}

std::shared_ptr<uml::gnss::Endpoint> uml::ohos::activeGnssEndpoint()
{
    const std::lock_guard lock(gnssLock);
    return activeEndpoint;
}

extern "C" void uml_ohos_shell_gnss_set_power_hook(
    UmlWorkerGnssPowerHook hook, void *context)
{
    const std::lock_guard lock(hookLock);
    powerHook = hook;
    powerContext = context;
}

extern "C" int uml_ohos_shell_gnss_report(const UmlWorkerGnssFix *fix)
{
    if (fix == nullptr || fix->version != UML_WORKER_GNSS_FIX_VERSION ||
        fix->size != sizeof(*fix))
        return -EINVAL;
    const auto endpoint = uml::ohos::activeGnssEndpoint();
    if (!endpoint)
        return -ENODEV;
    uml::gnss::Fix converted {};
    converted.utcNs = fix->utc_ns;
    converted.latitude = fix->latitude;
    converted.longitude = fix->longitude;
    converted.approximate = fix->approximate != 0;
    if (std::isfinite(fix->altitude))
        converted.altitude = fix->altitude;
    if (std::isfinite(fix->horizontal_accuracy))
        converted.horizontalAccuracy = fix->horizontal_accuracy;
    if (std::isfinite(fix->vertical_accuracy))
        converted.verticalAccuracy = fix->vertical_accuracy;
    if (std::isfinite(fix->speed))
        converted.speed = fix->speed;
    if (std::isfinite(fix->course))
        converted.course = fix->course;
    endpoint->report(converted);
    return 0;
}

extern "C" int uml_ohos_shell_gnss_clear(void)
{
    const auto endpoint = uml::ohos::activeGnssEndpoint();
    if (!endpoint)
        return -ENODEV;
    endpoint->clear();
    return 0;
}

extern "C" int uml_ohos_shell_gnss_powered(void)
{
    const auto endpoint = uml::ohos::activeGnssEndpoint();
    if (!endpoint)
        return -ENODEV;
    return endpoint->powered() ? 1 : 0;
}
