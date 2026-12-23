// SPDX-License-Identifier: GPL-2.0-or-later
#include "x86_fex_host.h"

#include <asm/hwcap.h>
#include <sys/auxv.h>

namespace uml::ohos {

const platform::HostCapabilities &x86_fex_host_capabilities() noexcept
{
    static const auto capabilities = [] {
        platform::HostCapabilities host{};
        const auto flags = getauxval(AT_HWCAP);
        const auto set = [&](platform::ArmFeature feature, unsigned long flag) {
            host.supported.set(static_cast<std::size_t>(feature), (flags & flag) != 0);
        };
        set(platform::ArmFeature::lse, HWCAP_ATOMICS);
        set(platform::ArmFeature::lse2, HWCAP_USCAT);
        set(platform::ArmFeature::aes, HWCAP_AES);
        set(platform::ArmFeature::pmull, HWCAP_PMULL);
        set(platform::ArmFeature::sha1, HWCAP_SHA1);
        set(platform::ArmFeature::sha256, HWCAP_SHA2);
        set(platform::ArmFeature::crc32, HWCAP_CRC32);
        return host;
    }();
    return capabilities;
}

} // namespace uml::ohos
