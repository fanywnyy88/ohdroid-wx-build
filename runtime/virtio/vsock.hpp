// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "backend.hpp"

namespace uml::vsock {
class Gateway;
}

namespace uml::ohos {

class VsockService final {
public:
    int start(const char *cacheDir);
    ~VsockService();

    const std::string &argument() const noexcept { return backend_.argument(); }

private:
    std::shared_ptr<vsock::Gateway> gateway_;
    VirtioBackend backend_;
};

} // namespace uml::ohos
