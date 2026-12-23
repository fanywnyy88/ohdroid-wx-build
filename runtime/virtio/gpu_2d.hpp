// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "display/frame_channel.hpp"
#include "vhost_user_device.hpp"

#include <memory>

namespace uml::ohos {

class VirtioGpu2d : public uml::virtio::VhostUserDevice {
public:
    [[nodiscard]] virtual std::uint64_t surfaceId() const noexcept = 0;
    // The guest display rotation the surface is presented with, in quarter
    // turns clockwise. The presenter turns the scanout back by it.
    [[nodiscard]] virtual std::uint32_t displayRotation() const noexcept { return 0; }
    virtual void notifyNativeFrame(std::uint32_t width, std::uint32_t height) = 0;
    virtual void disableScanout() noexcept = 0;
    [[nodiscard]] virtual bool hasResource(std::uint32_t id) const noexcept = 0;
};

// The scanout buffer may hold just the boot extent for fixed-size callers,
// or ScanoutCapacityBytes for a live desktop session.
std::unique_ptr<VirtioGpu2d> makeVirtioGpu2d(int pixels, int notifications, std::uint32_t scanoutWidth,
    std::uint32_t scanoutHeight, std::uint32_t displayDpi = 0);

} // namespace uml::ohos
