// SPDX-License-Identifier: GPL-2.0-or-later
#include "a64_host.h"

#include <asm/hwcap.h>
#include <sys/auxv.h>

namespace uml::ohos {

const cpu::HostCapabilities *a64_host_capabilities() noexcept
{
    // The standard A64 bank uses FP/SIMD and its exclusive-store completion
    // uses native CAS or CASP even during a baseline guest instruction.
    constexpr unsigned long required = HWCAP_FP | HWCAP_ASIMD | HWCAP_ATOMICS;
    const unsigned long flags = getauxval(AT_HWCAP);
    if ((flags & required) != required)
        return nullptr;
    const unsigned long flags2 = getauxval(AT_HWCAP2);

    static const cpu::HostCapabilities profile = [flags, flags2] {
        auto caps = cpu::baseline_host_capabilities();
        const auto present = [&caps](cpu::ArmFeature feature, bool has) {
            caps.supported.set(static_cast<std::size_t>(feature), has);
        };
        // The crypto, CRC32, LSE, RDM, dot-product, FHM and flag-manipulation
        // families run as the host's own instructions, and the ID-register
        // model reads them from these fields (id_registers.hpp). Every
        // upstream arm64 product presents the host's set; Android's
        // boringssl and conscrypt select them from AT_HWCAP. CRC32 also
        // gates the AArch32 decode profile: the r28 32-bit userspace runs
        // crc32cw before its linker finishes.
        const bool crc32 = (flags & HWCAP_CRC32) != 0;
        caps.fp16 = (flags & HWCAP_FPHP) != 0;
        caps.aes = (flags & HWCAP_AES) != 0;
        caps.pmull = (flags & HWCAP_PMULL) != 0;
        caps.sha1 = (flags & HWCAP_SHA1) != 0;
        caps.sha2 = (flags & HWCAP_SHA2) != 0;
        caps.sha3 = (flags & HWCAP_SHA3) != 0;
        caps.sha512 = (flags & HWCAP_SHA512) != 0;
        caps.crc32 = crc32;
        present(cpu::ArmFeature::lse, true);
        present(cpu::ArmFeature::lse2, (flags & HWCAP_USCAT) != 0);
        present(cpu::ArmFeature::rdm, (flags & HWCAP_ASIMDRDM) != 0);
        present(cpu::ArmFeature::dotprod, (flags & HWCAP_ASIMDDP) != 0);
        present(cpu::ArmFeature::fhm, (flags & HWCAP_ASIMDFHM) != 0);
        present(cpu::ArmFeature::flag_m, (flags & HWCAP_FLAGM) != 0);
        present(cpu::ArmFeature::flag_m2, (flags2 & HWCAP2_FLAGM2) != 0);
        present(cpu::ArmFeature::fp16, caps.fp16);
        present(cpu::ArmFeature::aes, caps.aes);
        present(cpu::ArmFeature::pmull, caps.pmull);
        present(cpu::ArmFeature::sha1, caps.sha1);
        present(cpu::ArmFeature::sha256, caps.sha2);
        present(cpu::ArmFeature::sha3, caps.sha3);
        present(cpu::ArmFeature::sha512, caps.sha512);
        present(cpu::ArmFeature::crc32, crc32);
        return caps;
    }();
    return &profile;
}

} // namespace uml::ohos
