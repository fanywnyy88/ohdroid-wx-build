// SPDX-License-Identifier: GPL-2.0-or-later
#include "cpu/arm64/gadgets/gadget_symbols.hpp"
#include "cpu/arm64/layout/assembly_layout.hpp"
#include "memory/tlb.hpp"

#include <AbilityKit/native_child_process.h>
#include <hilog/log.h>

extern "C" __attribute__((visibility("default")))
void UmlA64BankCheckMain(NativeChildProcess_Args)
{
    using namespace uml::cpu::arm64::gadgets;
    uml::cpu::arm64::CpuState cpu{};
    uml::memory::Tlb tlb;
    decltype(cpu.vectors) vectors{};
    vectors[0].bytes[0] = std::byte{0x5a};
    cpu.defer_fp_load(vectors.data(), 0, 0, 0);

    // Two guest instructions plus the FP entry that calls the real C++ helper.
    constexpr std::uintptr_t next_pc = 0x2008;
    const std::uintptr_t stream[] = {
        reinterpret_cast<std::uintptr_t>(uml_arm64_gadget_fp_link_entry),
        reinterpret_cast<std::uintptr_t>(selection::uml_arm64_gadget_move_wide_constant),
        0, 42,
        reinterpret_cast<std::uintptr_t>(selection::uml_arm64_gadget_svc),
        next_pc,
    };
    const auto result = uml_arm64_gadget_enter(stream, &cpu, &tlb, 2);
    const bool passed = result.event == static_cast<int>(uml::cpu::EngineEvent::system_call) &&
        result.executed == 2 && cpu.registers[0] == 42 && cpu.pc == next_pc &&
        cpu.fp_loaded && cpu.fp_dirty && cpu.vectors[0].bytes[0] == std::byte{0x5a};
    OH_LOG_Print(LOG_APP, passed ? LOG_INFO : LOG_ERROR, 0, "UMLPoC",
        "a64_bank_check passed=%{public}d event=%{public}d count=%{public}zu",
        passed, result.event, result.executed);
}
