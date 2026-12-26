// SPDX-License-Identifier: GPL-2.0-or-later
// A64 bridge adapted from Kernarium 538de0dddaa0af5779bfbf7bb8e12e0938c3389a,
// darwin/runtime/static_guest.cpp and darwin/runtime/guest_selector.cpp.
#include "session_state.h"

#include "a64_host.h"
#include "cpu/arm64/detail/pauth.hpp"
#include "cpu/arm64/floating_controls.hpp"
#include "cpu/arm64/fp_environment.hpp"
#include "cpu/arm64/id_registers.hpp"
#include "cpu/guest_identity.hpp"
#include "runtime/guest_entry.hpp"
#if !UML_GADGET_A64_ONLY
#include "runtime/aarch32_guest.hpp"
#endif
#include "uml_darwin_cpu.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace {

using uml::cpu::ExitReason;
using uml::cpu::arm64::CpuState;

constexpr std::uint32_t Nzcv = 0xf0000000;
constexpr std::uint32_t Dit = 0x01000000;
constexpr std::uint32_t Daif = 0x000003c0;
constexpr std::uint32_t SingleStep = 0x00200000;
constexpr std::uint32_t Mode32 = 0x00000010;
constexpr int SoftwareStep = 0x32;
constexpr std::size_t DispatchBudget = 64 * 1024;
constexpr bool TopByteIgnore = UML_OHOS_ARM64_TBI;

namespace {

std::atomic_int a32TraceLines{0};
std::atomic_flag a32TraceLock = ATOMIC_FLAG_INIT;
char a32TracePath[512];

/* Bounded, crash-durable record of the first AArch32 entries and exits.
 * Written beside uml-crash.txt so the ArkTS side can show it on the next
 * launch even when the worker is killed before the console is persisted. */
void a32Trace(const char *format, ...) noexcept
{
    if (a32TracePath[0] == '\0')
        return;
    if (a32TraceLines.fetch_add(1, std::memory_order_relaxed) >= 600)
        return;
    while (a32TraceLock.test_and_set(std::memory_order_acquire)) {}
    const int fd = open(a32TracePath, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd >= 0) {
        char line[384];
        va_list args;
        va_start(args, format);
        const int length = std::vsnprintf(line, sizeof(line), format, args);
        va_end(args);
        if (length > 0) {
            const std::size_t count = static_cast<std::size_t>(length) < sizeof(line) ?
                static_cast<std::size_t>(length) : sizeof(line) - 1;
            (void)write(fd, line, count);
        }
        close(fd);
    }
    a32TraceLock.clear(std::memory_order_release);
}

} // namespace

// The upstream PACGA lowering reads the task key just before its deferred FP image.
static_assert(offsetof(darwin_uml_guest_fp_registers, vectors) == 0);
static_assert(DARWIN_UML_ABI_GUEST_REGISTERS_SIZE -
    DARWIN_UML_ABI_GUEST_REGISTERS_PACGA_KEY_OFFSET == UML_ARM64_PACGA_KEY_BEFORE_VECTORS);

bool signal_return(CpuState &cpu, void *) noexcept
{
    if (cpu.pc != DARWIN_UML_SIGRETURN_TRAMPOLINE)
        return false;
    cpu.registers[8] = DARWIN_UML_NR_RT_SIGRETURN;
    cpu.pc += sizeof(std::uint32_t);
    return true;
}

void load_cpu(CpuState &cpu, const darwin_uml_guest_registers &regs,
    const darwin_uml_guest_fp_registers &fp, unsigned long tls, const uml::cpu::HostCapabilities &caps)
{
    std::copy_n(regs.x, 29, cpu.registers.begin());
    cpu.registers[29] = regs.fp;
    cpu.registers[30] = regs.lr;
    cpu.sp = regs.sp;
    cpu.pc = regs.pc;
    cpu.nzcv = regs.pstate & Nzcv;
    cpu.pstate_dit = (regs.pstate & Dit) != 0;
    cpu.pstate_daif = (regs.pstate & Daif) >> 6;
    cpu.tbi_enabled = TopByteIgnore;
    cpu.tls = tls;
    uml::runtime::clear_entry_monitor(cpu);
    cpu.defer_fp_load(fp.vectors, fp.fpcr, fp.fpsr, uml::cpu::arm64::fpcr_writable_mask_for(caps));
}

void save_cpu(CpuState &cpu, darwin_uml_guest_registers &regs,
    darwin_uml_guest_fp_registers &fp, unsigned long &tls)
{
    uml::cpu::arm64::restore_native_fp_environment(cpu);
    std::copy_n(cpu.registers.begin(), 29, regs.x);
    regs.fp = cpu.registers[29];
    regs.lr = cpu.registers[30];
    regs.sp = cpu.sp;
    regs.pc = cpu.pc;
    regs.pstate = (regs.pstate & ~(Nzcv | Dit | Daif)) | (cpu.nzcv & Nzcv) |
        (cpu.pstate_dit ? Dit : 0U) | (static_cast<std::uint32_t>(cpu.pstate_daif & 15U) << 6);
    regs.fpmr = 0;
    regs.svcr = 0;
    tls = cpu.tls;
    fp.fpcr = cpu.effective_fpcr();
    fp.fpsr = cpu.effective_fpsr();
    if (cpu.fp_dirty)
        std::memcpy(fp.vectors, cpu.vectors.data(), sizeof(fp.vectors));
}

int report_exit(darwin_uml_guest_registers &regs, const uml::cpu::ExecutionResult &result, bool stopped)
{
    switch (result.reason) {
    case ExitReason::system_call:
        return DARWIN_UML_EVENT_SYSCALL;
    case ExitReason::memory_fault:
        return uml::runtime::report_memory_fault(regs, result.fault);
    case ExitReason::interrupt:
        return stopped ? DARWIN_UML_EVENT_STOP : DARWIN_UML_EVENT_INTERRUPT;
    case ExitReason::instruction_budget:
        return DARWIN_UML_EVENT_INTERRUPT;
    case ExitReason::illegal_instruction:
        return DARWIN_UML_EVENT_ILLEGAL_INSTRUCTION;
    case ExitReason::breakpoint:
    case ExitReason::single_step:
        regs.fault.error_code = 0;
        regs.fault.address = regs.pc;
        regs.fault.trap_number = result.reason == ExitReason::single_step ? SoftwareStep : 0;
        return DARWIN_UML_EVENT_BREAKPOINT;
    case ExitReason::floating_point_trap:
        regs.fault.error_code = static_cast<std::int32_t>(result.syndrome);
        regs.fault.address = regs.pc;
        regs.fault.trap_number = 0;
        return DARWIN_UML_EVENT_FLOATING_POINT_TRAP;
    case ExitReason::pc_alignment:
        regs.fault.error_code = 0;
        regs.fault.address = result.fault.address;
        regs.fault.trap_number = 0;
        return DARWIN_UML_EVENT_PC_ALIGNMENT;
    case ExitReason::sme_access:
    case ExitReason::fatal:
        return DARWIN_UML_EVENT_FATAL;
    }
    return DARWIN_UML_EVENT_FATAL;
}

} // namespace

extern "C" void uml_ohos_enable_a32_trace(const char *cache_dir)
{
    if (cache_dir == nullptr || cache_dir[0] != '/')
        return;
    std::snprintf(a32TracePath, sizeof(a32TracePath), "%s/uml-a32-trace.txt", cache_dir);
}

extern "C" int darwin_uml_enter_guest(void *registers, void *fp_registers,
    unsigned long fp_size, unsigned long generation, unsigned long *tls)
{
    auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    const auto *caps = uml::ohos::a64_host_capabilities();
    if (!session || !caps || !registers || !fp_registers || !tls ||
        fp_size != DARWIN_UML_ABI_GUEST_ARM64_TAIL_SIZE)
        return DARWIN_UML_EVENT_FATAL;
    auto *state = session->execution();
    if (!state)
        return DARWIN_UML_EVENT_FATAL;
    auto &regs = *static_cast<darwin_uml_guest_registers *>(registers);
    auto &fp = *static_cast<darwin_uml_guest_fp_registers *>(fp_registers);
    if (regs.svcr != 0)
        return DARWIN_UML_EVENT_FATAL;
    if (regs.pstate & Mode32) {
#if UML_GADGET_A64_ONLY
        return DARWIN_UML_EVENT_FATAL;
#else
        namespace a32 = uml::runtime::aarch32;
        if (!a32::entry_is_valid(regs)) {
            a32Trace("invalid pc=%08x pstate=%08x svcr=%u tls=%08x\n",
                static_cast<unsigned>(regs.pc), static_cast<unsigned>(regs.pstate),
                static_cast<unsigned>(regs.svcr), static_cast<unsigned>(*tls));
            return DARWIN_UML_EVENT_FATAL;
        }
        a32Trace("enter pc=%08x pstate=%08x x0=%08x x1=%08x sp=%08x lr=%08x tls=%08x\n",
            static_cast<unsigned>(regs.pc), static_cast<unsigned>(regs.pstate),
            static_cast<unsigned>(regs.x[0]), static_cast<unsigned>(regs.x[1]),
            static_cast<unsigned>(regs.sp), static_cast<unsigned>(regs.lr),
            static_cast<unsigned>(*tls));
        auto &cpu = state->registers;
        a32::load_a32_cpu(cpu, regs, fp, *tls, uml::cpu::arm64::fpcr_writable_mask_for(*caps));
        uml::cpu::ExecutionRequest request{.cpu = cpu, .memory = state->memory,
            .translated_memory = &state->memory, .generation = generation,
            .instruction_budget = DispatchBudget, .interrupt = state->interrupt,
            .single_step = (regs.pstate & SingleStep) != 0};
        const auto result = state->engine->run_aarch32(request);
        uml::cpu::arm64::restore_native_fp_environment(cpu);
        a32::save_a32_cpu(cpu, regs, fp, *tls);
        const int event = a32::exit_event(regs, cpu, result, session->stop.load(std::memory_order_acquire));
        a32Trace("exit event=%d reason=%d pc=%08x x0=%08x x1=%08x fault=%08x\n",
            event, static_cast<int>(result.reason), static_cast<unsigned>(regs.pc),
            static_cast<unsigned>(regs.x[0]), static_cast<unsigned>(regs.x[1]),
            static_cast<unsigned>(result.fault.address));
        return event;
#endif
    }
    if (regs.pc == DARWIN_UML_SIGRETURN_TRAMPOLINE) {
        regs.x[8] = DARWIN_UML_NR_RT_SIGRETURN;
        regs.pc += sizeof(std::uint32_t);
        return DARWIN_UML_EVENT_SYSCALL;
    }

    auto &cpu = state->registers;
    load_cpu(cpu, regs, fp, *tls, *caps);
    uml::cpu::ExecutionRequest request{.cpu = cpu, .memory = state->memory,
        .translated_memory = &state->memory, .generation = generation,
        .instruction_budget = DispatchBudget, .interrupt = state->interrupt,
        .boundary = signal_return, .single_step = (regs.pstate & SingleStep) != 0};
    const auto result = state->engine->run(request);
    save_cpu(cpu, regs, fp, *tls);
    return report_exit(regs, result, session->stop.load(std::memory_order_acquire));
}

extern "C" unsigned long darwin_uml_guest_hwcap(void)
{
    const auto *caps = uml::ohos::a64_host_capabilities();
    return caps == nullptr ? 0 : uml::cpu::arm64::detail::guest_hwcaps(*caps)[0];
}

extern "C" unsigned long darwin_uml_guest_hwcap2(void)
{
    const auto *caps = uml::ohos::a64_host_capabilities();
    return caps == nullptr ? 0 : uml::cpu::arm64::detail::guest_hwcaps(*caps)[1];
}

static unsigned long CompatHwcap(unsigned index)
{
#if UML_GADGET_A64_ONLY
    (void)index;
    return 0;
#else
    const auto *caps = uml::ohos::a64_host_capabilities();
    if (!caps)
        return 0;
    const auto words = uml::cpu::arm64::detail::guest_compat_hwcaps(*caps);
    /* Experiment: hide the optional 32-bit crypto extensions so BoringSSL's
     * 32-bit self-test selects its portable implementations. The decode
     * profile stays unchanged, so code that executes these instructions
     * unconditionally (the 32-bit linker's crc32cw) still decodes them. */
    constexpr unsigned long hidden = 0x1fUL; /* HWCAP2 AES, PMULL, SHA1, SHA2, CRC32 */
    static std::atomic_bool traced{false};
    if (!traced.exchange(true, std::memory_order_relaxed))
        a32Trace("compat hwcap=%lx hwcap2=%lx advertised2=%lx\n",
            words[0], words[1], words[1] & ~hidden);
    return index == 0 ? words[0] : words[1] & ~hidden;
#endif
}

extern "C" unsigned long darwin_uml_guest_compat_hwcap(void) { return CompatHwcap(0); }
extern "C" unsigned long darwin_uml_guest_compat_hwcap2(void) { return CompatHwcap(1); }
extern "C" unsigned long darwin_uml_guest_sme_vector_length(void) { return 0; }
extern "C" unsigned long darwin_uml_guest_top_byte_ignore(void) { return TopByteIgnore; }
extern "C" const char *darwin_uml_guest_cpu_model_name(void) { return uml::cpu::guest_cpu_model_name_storage; }
