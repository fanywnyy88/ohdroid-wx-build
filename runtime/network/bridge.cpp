// SPDX-License-Identifier: GPL-2.0-or-later
// Adapts Kernarium 538de0d, darwin/device/network/device.cpp, to the OHOS session.
#include "../session/session_state.h"
#include "uml_darwin_network.h"
#include "uml_slirp_net.h"

#include <cerrno>

namespace {

void *provider()
{
    const auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    return session ? session->network : nullptr;
}

} // namespace

extern "C" int darwin_uml_net_open(unsigned char mac[6], unsigned int *mtu)
{
    const auto context = provider();
    return context ? uml_slirp_net_open(context, mac, mtu) : -ENODEV;
}

extern "C" int darwin_uml_net_irq_fd(void)
{
    const auto context = provider();
    return context ? uml_slirp_net_irq_fd(context) : -ENODEV;
}

extern "C" int darwin_uml_net_read(void *buffer, unsigned long capacity)
{
    const auto context = provider();
    return context ? uml_slirp_net_read(context, buffer, capacity) : -ENODEV;
}

extern "C" int darwin_uml_net_write(const void *buffer, unsigned long length)
{
    const auto context = provider();
    return context ? uml_slirp_net_write(context, buffer, length) : -ENODEV;
}
