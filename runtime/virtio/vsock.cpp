// SPDX-License-Identifier: GPL-2.0-or-later
#include "vsock.hpp"
#include "uml_shell.h"
#include "virtio_vsock_device.hpp"

#include <cerrno>
#include <chrono>
#include <mutex>
#include <new>
#include <system_error>

namespace {

std::mutex gatewayLock;
std::shared_ptr<uml::vsock::Gateway> activeGateway;

} // namespace

int uml::ohos::VsockService::start(const char *cacheDir)
{
    try {
        gateway_ = std::make_shared<vsock::Gateway>();
        constexpr unsigned virtioVsockId = 19;
        /* The Apple launcher's device order fixes the platform IDs: the
         * console/GPU takes 0, the battery 1, the keyboard, mouse and
         * absolute touch devices 2-4; the vsock device takes the next one. */
        constexpr int platformId = 5;
        const int error = backend_.start(cacheDir, virtioVsockId, [gateway = gateway_](int) {
            return std::make_unique<vsock::VirtioVsockDevice>(gateway);
        }, platformId);
        if (error)
            return error;
        const std::lock_guard lock(gatewayLock);
        activeGateway = gateway_;
        return 0;
    } catch (const std::system_error &error) {
        return error.code().value();
    }
}

uml::ohos::VsockService::~VsockService()
{
    if (!gateway_)
        return;

    {
        const std::lock_guard lock(gatewayLock);
        if (activeGateway == gateway_)
            activeGateway.reset();
    }
    gateway_->close(ECONNRESET);
}

extern "C" int uml_ohos_shell_connect_vsock(std::uint32_t port, std::uint32_t timeoutMs)
{
    std::shared_ptr<uml::vsock::Gateway> gateway;
    {
        const std::lock_guard lock(gatewayLock);
        gateway = activeGateway;
    }
    if (!gateway)
        return -ENODEV;

    try {
        return uml::vsock::Endpoint(std::move(gateway)).connect(port, std::chrono::milliseconds(timeoutMs));
    } catch (const std::bad_alloc &) {
        return -ENOMEM;
    } catch (const std::system_error &error) {
        return -error.code().value();
    }
}
