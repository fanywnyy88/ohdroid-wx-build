// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "backend.hpp"
#include "session/worker_gnss.h"

#include <memory>

namespace uml::gnss {
class Endpoint;
}

namespace uml::ohos {

/* The guest's Kernarium GNSS receiver (Virtio device 65534). The device is
 * attached for the whole session; whether anything reaches the guest depends
 * on Android powering the receiver, which its HAL does when a location client
 * appears. The App feeds the endpoint through the worker's exported calls. */
class GnssService final {
public:
    int start(const char *cacheDir);
    ~GnssService();

    const std::string &argument() const noexcept { return backend_.argument(); }

private:
    std::shared_ptr<gnss::Endpoint> endpoint_;
    VirtioBackend backend_;
};

/* The endpoint of the running session, or null before it starts. */
std::shared_ptr<gnss::Endpoint> activeGnssEndpoint();

} // namespace uml::ohos

/* The worker's GNSS exports, converted against the endpoint's C++ types. The
 * public UmlWorkerGnss* names live in worker_run.cpp: the worker links with
 * --exclude-libs,ALL, so a C export defined in this static library would be
 * hidden from dlsym. */
extern "C" int uml_ohos_shell_gnss_report(const struct UmlWorkerGnssFix *fix);
extern "C" int uml_ohos_shell_gnss_clear(void);
extern "C" int uml_ohos_shell_gnss_powered(void);
extern "C" void uml_ohos_shell_gnss_set_power_hook(UmlWorkerGnssPowerHook hook, void *context);
