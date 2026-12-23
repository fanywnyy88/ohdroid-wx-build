// SPDX-License-Identifier: GPL-2.0-or-later
#include "battery.hpp"

#include "host_battery.hpp"
#include "virtio_battery_device.hpp"

#include <BasicServicesKit/ohbattery_info.h>

#include <cstdint>
#include <memory>
#include <system_error>

namespace {

/* The image's SELinux policy labels the battery's power-supply class by its
 * position among the Virtio devices: virtio-uml.1/virtio1. The battery is
 * therefore the second device the command line names, straight after the
 * GPU, as the Apple launchers pass it. Two devices may not share a platform
 * ID: the guest registers one platform device per ID. */
constexpr int BatteryPlatformId = 1;

/* The guest's power-supply driver binds this local experimental Virtio ID. */
constexpr std::uint32_t BatteryDeviceId = 65535;

bool hasExternalPower(BatteryInfo_BatteryPluggedType plugged) noexcept
{
    return plugged == PLUGGED_TYPE_AC || plugged == PLUGGED_TYPE_USB ||
        plugged == PLUGGED_TYPE_WIRELESS;
}

/* OHOS's C interface states the capacity and the plugged type, not the
 * charging state the Apple host reports: a battery on external power charges
 * until it reads full. */
class OhosBatteryProvider final : public uml::platform::HostBatteryProvider {
public:
    uml::platform::HostBatteryState state() noexcept override
    {
        const int32_t capacity = OH_BatteryInfo_GetCapacity();
        uml::platform::HostBatteryState state;
        state.percentage = capacity >= 0 && capacity <= 100
            ? static_cast<std::uint8_t>(capacity) : 100;
        state.externalPower = hasExternalPower(OH_BatteryInfo_GetPluggedType());
        state.present = true;
        if (!state.externalPower)
            state.status = uml::platform::HostBatteryStatus::discharging;
        else if (state.percentage >= 100)
            state.status = uml::platform::HostBatteryStatus::full;
        else
            state.status = uml::platform::HostBatteryStatus::charging;
        return state;
    }
};

} // namespace

int uml::ohos::BatteryService::start(const char *cacheDir)
{
    try {
        return backend_.start(cacheDir, BatteryDeviceId, [](int) {
            return std::make_unique<uml::battery::VirtioBatteryDevice>(
                std::make_unique<OhosBatteryProvider>());
        }, BatteryPlatformId);
    } catch (const std::system_error &error) {
        return error.code().value();
    }
}
