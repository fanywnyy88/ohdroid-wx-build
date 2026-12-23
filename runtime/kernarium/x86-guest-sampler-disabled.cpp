// SPDX-License-Identifier: GPL-2.0-or-later
#include "cpu/x86_64/gadgets/guest_sampler.hpp"

namespace uml::cpu::x86_64::gadgets::diagnostics {

GuestSamplingSlot *guest_sampling_register() noexcept
{
    // Kernarium's diagnostic sampler suspends and inspects Mach threads.
    return nullptr;
}

void guest_sampling_unregister(GuestSamplingSlot &) noexcept {}

void guest_sampling_enter(GuestSamplingSlot &, const SampledRun &) noexcept {}

void guest_sampling_leave(GuestSamplingSlot &, const SampledRun *) noexcept {}

void guest_sampling_translated(const TranslatedCode &,
    ::uml::memory::GuestAddressSpace &, void *) noexcept
{
}

} // namespace uml::cpu::x86_64::gadgets::diagnostics
