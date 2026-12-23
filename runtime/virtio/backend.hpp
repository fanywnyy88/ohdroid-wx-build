// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "platform/descriptor.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace uml::virtio { class VhostUserDevice; }

namespace uml::ohos {

using DeviceFactory = std::function<std::unique_ptr<uml::virtio::VhostUserDevice>(int connection)>;

class VirtioBackend final {
public:
    enum class ConnectionMode { Single, Reconnect };

    ~VirtioBackend();
    int start(const char *cacheDir, std::uint32_t deviceId, DeviceFactory factory, int platformId = 0,
        ConnectionMode mode = ConnectionMode::Single);
    const std::string &argument() const { return argument_; }

private:
    void serve(ConnectionMode mode) noexcept;

    uml::platform::UniqueDescriptor listener_;
    uml::platform::UniqueDescriptor wake_;
    std::atomic_bool stopping_{false};
    DeviceFactory factory_;
    std::thread worker_;
    std::string socketDirectory_;
    std::string socket_;
    std::string argument_;
};

std::unique_ptr<uml::virtio::VhostUserDevice> makeVirtioConsole(int connection);

} // namespace uml::ohos
