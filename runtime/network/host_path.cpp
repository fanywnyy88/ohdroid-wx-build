// SPDX-License-Identifier: GPL-2.0-or-later
// OHOS implementation of the path monitor used by the Kernarium 538de0d
// SLiRP provider in darwin/device/network/slirp/provider.cpp.
#include "platform/host_network_path.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <hilog/log.h>
#include <network/netmanager/net_connection.h>

namespace {

in_addr read_default_dns()
{
    NetConn_NetHandle network{};
    NetConn_ConnectionProperties links{};
    if (OH_NetConn_GetDefaultNet(&network) != 0 || network.netId <= 0 ||
        OH_NetConn_GetConnectionProperties(&network, &links) != 0)
        return {};

    for (int index = 0; index < links.dnsListSize && index < NETCONN_MAX_ADDR_SIZE; ++index) {
        in_addr address{};
        if (inet_pton(AF_INET, links.dnsList[index].address, &address) != 1)
            continue;
        const auto host = ntohl(address.s_addr);
        if (host != 0 && (host >> 24) != 127 && (host >> 28) < 14)
            return address;
    }
    return {};
}

} // namespace

extern "C" int uml_ohos_default_dns(in_addr *address)
{
    using Clock = std::chrono::steady_clock;
    static std::mutex lock;
    static Clock::time_point expires;
    static in_addr server;

    // SLiRP also consults this on inbound packets. Bound NetManager IPC
    // without retaining the router's DNS address across a network change.
    std::lock_guard guard(lock);
    const auto now = Clock::now();
    if (now >= expires) {
        server = read_default_dns();
        expires = now + std::chrono::seconds(1);
    }
    if (server.s_addr == 0)
        return -1;
    *address = server;
    return 0;
}

namespace uml::platform {
namespace {

std::mutex monitor_lock;
HostNetworkPathState *observed_path;
int32_t default_network = -1;

void report(bool available)
{
    observed_path->report(available);
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLNet", "host_available=%{public}d", static_cast<int>(available));
}

void network_available(NetConn_NetHandle *handle)
{
    std::lock_guard guard(monitor_lock);
    if (observed_path && handle) {
        default_network = handle->netId;
        report(true);
    }
}

void network_lost(NetConn_NetHandle *handle)
{
    std::lock_guard guard(monitor_lock);
    if (observed_path && handle && default_network == handle->netId) {
        default_network = -1;
        report(false);
    }
}

void network_unavailable()
{
    std::lock_guard guard(monitor_lock);
    if (observed_path) {
        default_network = -1;
        report(false);
    }
}

class OhOsPathMonitor final : public HostNetworkPathMonitor {
public:
    explicit OhOsPathMonitor(HostNetworkPathState &state)
    {
        {
            std::lock_guard guard(monitor_lock);
            if (observed_path)
                return;
            observed_path = &state;
        }
        callbacks_.onNetworkAvailable = network_available;
        callbacks_.onNetLost = network_lost;
        callbacks_.onNetUnavailable = network_unavailable;
        const auto result = OH_NetConn_RegisterDefaultNetConnCallback(&callbacks_, &id_);
        if (result != 0) {
            std::lock_guard guard(monitor_lock);
            observed_path = nullptr;
            OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLNet", "register_path_monitor=%{public}d", result);
            return;
        }
        registered_ = true;
        NetConn_NetHandle initial{};
        const bool available = OH_NetConn_GetDefaultNet(&initial) == 0 && initial.netId > 0;
        std::lock_guard guard(monitor_lock);
        if (state.reports() == 0) {
            default_network = available ? initial.netId : -1;
            report(available);
        }
    }

    ~OhOsPathMonitor() override
    {
        if (!registered_)
            return;
        {
            std::lock_guard guard(monitor_lock);
            observed_path = nullptr;
            default_network = -1;
        }
        (void) OH_NetConn_UnregisterNetConnCallback(id_);
    }

    bool failed() const noexcept override { return !registered_; }

private:
    NetConn_NetConnCallback callbacks_{};
    uint32_t id_{};
    bool registered_{};
};

} // namespace

std::unique_ptr<HostNetworkPathMonitor> makeAppleHostNetworkPathMonitor(HostNetworkPathState &state)
{
    return std::make_unique<OhOsPathMonitor>(state);
}

} // namespace uml::platform
