// SPDX-License-Identifier: GPL-2.0-or-later
// Guest register and event conversion adapted from Kernarium
// 538de0dddaa0af5779bfbf7bb8e12e0938c3389a, darwin/runtime/static_guest.cpp.
#include "session_state.h"

#include "cpu/guest_identity.hpp"
#include "cpu/x86_64/segments.hpp"
#include "uml_darwin_cpu.h"

#include <algorithm>
#include <cstring>
#include <hilog/log.h>
#if DARWIN_UML_X86_64_USERSPACE_ONLY
#include <asm/hwcap.h>
#include <cstdlib>
#include <sys/auxv.h>
#endif

namespace {

namespace x86_64 = uml::cpu::x86_64;
constexpr std::size_t dispatch_budget = 64 * 1024;
constexpr std::uint32_t x86_64_fp_marker = 0x5838'3634U;
constexpr std::size_t x86_64_register_count = 16;
constexpr std::size_t x86_64_rflags_slot = 16;
constexpr std::size_t x86_64_fs_base_slot = 17;
constexpr std::size_t x86_64_gs_base_slot = 18;
constexpr std::size_t x86_64_x87_significand_slot = 19;
constexpr std::size_t x86_64_x87_exponent_slot = 27;
constexpr std::size_t x86_32_tls_entry_count = DARWIN_UML_COMPAT_TLS_COUNT;
constexpr std::uint64_t x86_64_compatibility_syscall = 1ULL << 32U;
/* The kernel's own mark of an i386 task, which it keeps in this bit and the
 * host hands back untouched: the execution mode follows CS. */
constexpr std::uint64_t x86_64_i386_task = 1ULL << 33U;
/* The x86 slice's PR_SET_TSC(PR_TSC_SIGSEGV) task state. */
constexpr std::uint64_t x86_64_timestamp_faults = 1ULL << 34U;

constexpr std::int32_t x86_64_debug_trap = 1;
constexpr std::uint32_t x86_64_bound_range = 5;
constexpr std::uint32_t x86_64_segment_not_present = 11;
constexpr std::int32_t x86_64_alignment_check = 17;
/* DR6.BS: the #DB is a single step. Reported as its error code, so Linux
 * tells a step from ICEBP, which leaves DR6 clear, as x86 Linux reads DR6. */
constexpr std::int32_t x86_64_debug_single_step = 1 << 14;

/* Loads the state the kernel hands over, and returns the #GP, #NP or #SS an
 * unusable CS or SS raises before any instruction runs. */
x86_64::SegmentFault load_x86_cpu(x86_64::CpuState &cpu,
	const darwin_uml_guest_registers &registers,
	const darwin_uml_guest_fp_registers &fp) noexcept
{
	std::copy_n(std::begin(registers.x), x86_64_register_count,
		cpu.registers.begin());
	cpu.timestamp_faults = (registers.svcr & x86_64_timestamp_faults) != 0;
	/* Linux runs userspace with IF set, and no user instruction can clear
	 * it (CLI and STI raise #GP; POPF and IRET keep it). The kernel sets IF
	 * and the reserved bit at execve and keeps both through sigreturn and
	 * tracer writes, which may change only the flags Linux lets them change.
	 * Setting both here too keeps that guarantee for any image the kernel
	 * hands over, and they reach the kernel on the way out. */
	cpu.rflags = registers.x[x86_64_rflags_slot] |
		x86_64::rflags_reserved | x86_64::rflags_interrupt;
	/* Bridge ABI 20: the TLS descriptors of every task, one struct
	 * user_desc each, slot i at GDT entry 12 + i; and in fp the address of
	 * the task's LDT, or zero. */
	static_assert(x86_32_tls_entry_count == std::tuple_size_v<
		decltype(cpu.tls_descriptors)>);
	for (std::size_t index = 0; index < x86_32_tls_entry_count; ++index)
		cpu.tls_descriptors[index] = x86_64::tls_descriptor(
			registers.compat_tls[index][0], registers.compat_tls[index][1]);
	cpu.ldt = reinterpret_cast<const std::uint64_t *>(registers.fp);
	cpu.fs_base = registers.x[x86_64_fs_base_slot];
	cpu.gs_base = registers.x[x86_64_gs_base_slot];
	cpu.deferred_flags = {};
	for (std::size_t index = 0; index < 4; ++index)
		cpu.segment_selectors[index] = static_cast<std::uint16_t>(
			registers.fpmr >> (index * 16U));
	for (std::size_t index = 4; index < 6; ++index)
		cpu.segment_selectors[index] = static_cast<std::uint16_t>(
			registers.svcr >> ((index - 4U) * 16U));
	cpu.system_call_32bit =
		(registers.svcr & x86_64_compatibility_syscall) != 0;
	if (fp.reserved[1] == x86_64_fp_marker) {
		static_assert(sizeof(cpu.vectors) == sizeof(fp.vectors));
		std::memcpy(cpu.vectors.data(), fp.vectors, sizeof(fp.vectors));
		cpu.mxcsr = fp.fpsr;
		cpu.x87_control = static_cast<std::uint16_t>(fp.fpcr);
		cpu.x87_status = static_cast<std::uint16_t>(fp.fpcr >> 16U);
		cpu.x87_tag = static_cast<std::uint16_t>(fp.reserved[0]);
		cpu.x87_top = static_cast<std::uint8_t>(fp.reserved[0] >> 16U);
		for (std::size_t index = 0; index < cpu.x87.size(); ++index) {
			cpu.x87[index].significand =
				registers.x[x86_64_x87_significand_slot + index];
			const auto packed = registers.x[
				x86_64_x87_exponent_slot + index / 4U];
			cpu.x87[index].sign_exponent = static_cast<std::uint16_t>(
				packed >> ((index % 4U) * 16U));
			cpu.mmx[index] = cpu.x87[index].significand;
		}
	} else {
		cpu.vectors = {};
		cpu.mmx = {};
		cpu.x87 = {};
		cpu.mxcsr = 0x1f80;
		cpu.x87_control = 0x037f;
		cpu.x87_status = 0;
		cpu.x87_tag = 0xffff;
		cpu.x87_top = 0;
	}
	/* The descriptor caches, and the mode, which follows CS. */
	const auto fault = x86_64::enter_segments(cpu);
	cpu.rip = x86_64::normalize_instruction_pointer(
		cpu.execution_mode, registers.pc);
	return fault;
}

void save_x86_cpu(x86_64::CpuState &cpu,
	darwin_uml_guest_registers &registers,
	darwin_uml_guest_fp_registers &fp) noexcept
{
	x86_64::materialize_flags(cpu);
	std::copy(cpu.registers.begin(), cpu.registers.end(),
		std::begin(registers.x));
	registers.pc = x86_64::normalize_instruction_pointer(
		cpu.execution_mode, cpu.rip);
	registers.x[x86_64_rflags_slot] = cpu.rflags;
	registers.x[x86_64_fs_base_slot] = cpu.fs_base;
	registers.x[x86_64_gs_base_slot] = cpu.gs_base;
	for (std::size_t index = 0; index < cpu.x87.size(); ++index)
		registers.x[x86_64_x87_significand_slot + index] =
			cpu.x87[index].significand;
	for (std::size_t group = 0; group < 2; ++group) {
		std::uint64_t packed{};
		for (std::size_t index = 0; index < 4; ++index)
			packed |= static_cast<std::uint64_t>(
				cpu.x87[group * 4U + index].sign_exponent) <<
				(index * 16U);
		registers.x[x86_64_x87_exponent_slot + group] = packed;
	}
	registers.fpmr = 0;
	for (std::size_t index = 0; index < 4; ++index)
		registers.fpmr |= static_cast<std::uint64_t>(
			cpu.segment_selectors[index]) << (index * 16U);
	registers.svcr = static_cast<std::uint64_t>(cpu.segment_selectors[4]) |
		(static_cast<std::uint64_t>(cpu.segment_selectors[5]) << 16U) |
		(cpu.system_call_32bit ? x86_64_compatibility_syscall : 0U) |
		(registers.svcr & x86_64_i386_task) |
		(cpu.timestamp_faults ? x86_64_timestamp_faults : 0U);
	static_assert(sizeof(cpu.vectors) == sizeof(fp.vectors));
	std::memcpy(fp.vectors, cpu.vectors.data(), sizeof(fp.vectors));
	fp.fpsr = cpu.mxcsr;
	fp.fpcr = static_cast<std::uint32_t>(cpu.x87_control) |
		(static_cast<std::uint32_t>(cpu.x87_status) << 16U);
	fp.reserved[0] = static_cast<std::uint32_t>(cpu.x87_tag) |
		(static_cast<std::uint32_t>(cpu.x87_top) << 16U);
	fp.reserved[1] = x86_64_fp_marker;
}

/* A fault-class exception saves RFLAGS with RF set, so that the faulting
 * instruction does not raise its instruction breakpoint again when it is
 * resumed; a trap saves the flags as they are, and RF is clear by then.
 * Native Linux shows that image in the signal frame and to a tracer. */
void save_x86_fault_flags(darwin_uml_guest_registers &registers) noexcept
{
	registers.x[x86_64_rflags_slot] |= x86_64::rflags_resume;
}

/* The event a dispatch of x86 code leaves for the kernel. Always inlined,
 * so the gadget entry keeps its single body. */
[[gnu::always_inline]] inline int finish_x86_run(
	darwin_uml_guest_registers &registers,
	darwin_uml_guest_fp_registers &fp, bool stopped,
	x86_64::CpuState &cpu, bool stepping,
	::uml::runtime::X86RunResult &run) noexcept
{
	if (stepping &&
		run.execution.reason == uml::cpu::ExitReason::instruction_budget)
		run.execution.reason = uml::cpu::ExitReason::single_step;
	const auto &result = run.execution;
	save_x86_cpu(cpu, registers, fp);
	int event = DARWIN_UML_EVENT_FATAL;
	switch (result.reason) {
	case uml::cpu::ExitReason::system_call:
		event = DARWIN_UML_EVENT_SYSCALL;
		break;
	case uml::cpu::ExitReason::memory_fault:
		if (result.fault.alignment) {
			/* #AC, a fault with an error code of zero, which x86 Linux
			 * delivers with no address. */
			registers.fault.error_code = 0;
			registers.fault.address = 0;
			registers.fault.trap_number = x86_64_alignment_check;
			save_x86_fault_flags(registers);
			event = DARWIN_UML_EVENT_DATA_ALIGNMENT;
			break;
		}
		registers.fault.error_code = result.fault.access ==
			uml::memory::MemoryAccess::write ? DARWIN_UML_FAULT_WRITE :
			result.fault.access == uml::memory::MemoryAccess::execute ?
				DARWIN_UML_FAULT_EXECUTE : 0;
		registers.fault.address = result.fault.address;
		registers.fault.trap_number = DARWIN_UML_FAULT_PAGE;
		save_x86_fault_flags(registers);
		event = DARWIN_UML_EVENT_FAULT;
		break;
	case uml::cpu::ExitReason::interrupt:
	case uml::cpu::ExitReason::instruction_budget:
		event = stopped ?
			DARWIN_UML_EVENT_STOP : DARWIN_UML_EVENT_INTERRUPT;
		break;
	case uml::cpu::ExitReason::illegal_instruction:
		save_x86_fault_flags(registers);
		event = DARWIN_UML_EVENT_ILLEGAL_INSTRUCTION;
		break;
	case uml::cpu::ExitReason::breakpoint:
		/* #DB from ICEBP, #BP and #OF are traps; #BR, #NP, #SS and #GP
		 * are faults. */
		registers.fault.error_code = run.error_code;
		registers.fault.address = cpu.rip;
		registers.fault.trap_number = static_cast<std::int32_t>(
			result.syndrome);
		if (result.syndrome == x86_64_bound_range ||
			result.syndrome == x86_64_segment_not_present ||
			result.syndrome == ::uml::runtime::x86_stack_segment_fault ||
			result.syndrome == ::uml::runtime::x86_general_protection)
			save_x86_fault_flags(registers);
		event = DARWIN_UML_EVENT_BREAKPOINT;
		break;
	case uml::cpu::ExitReason::single_step:
		registers.fault.error_code = x86_64_debug_single_step;
		registers.fault.address = cpu.rip;
		registers.fault.trap_number = x86_64_debug_trap;
		event = DARWIN_UML_EVENT_BREAKPOINT;
		break;
	case uml::cpu::ExitReason::floating_point_trap:
		/* #DE, #MF or #XM, each a fault. The kernel derives the code of
		 * #MF and #XM from the error code, then clears it. */
		registers.fault.error_code = run.error_code;
		registers.fault.address = cpu.rip;
		registers.fault.trap_number = static_cast<std::int32_t>(
			result.syndrome);
		save_x86_fault_flags(registers);
		event = DARWIN_UML_EVENT_FLOATING_POINT_TRAP;
		break;
	case uml::cpu::ExitReason::pc_alignment:
	case uml::cpu::ExitReason::sme_access:
	case uml::cpu::ExitReason::fatal:
		break;
	}
	return event;
}

} // namespace

void uml::ohos::log_x86_execution_engine() noexcept
{
#if DARWIN_UML_X86_64_JIT
    if (runtime::x86_jit_available()) {
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLX86", "UML_X86_ENGINE=fex");
        return;
    }
    OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLX86", "FEX unavailable; using the gadget executor");
#endif
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLX86", "UML_X86_ENGINE=gadget");
#if DARWIN_UML_X86_64_USERSPACE_ONLY
    // Release devices keep WARN and above; this line tells a field report
    // which of the two locked-operand modes the engine chose. The engine
    // decides it from HWCAP_USCAT and the UML_X86_FORCE_NO_LSE2 override
    // (runtime/kernarium/x86-gadget-host-lse2.patch); the same two inputs
    // are read here for the report.
    const char *const forced = std::getenv("UML_X86_FORCE_NO_LSE2");
    if (forced != nullptr && *forced != '\0' && std::strcmp(forced, "0") != 0)
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLX86",
            "UML_X86_FORCE_NO_LSE2: unaligned locked operands take the split lock");
    else if ((getauxval(AT_HWCAP) & HWCAP_USCAT) == 0)
        OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLX86",
            "host lacks FEAT_LSE2; unaligned locked operands take the split lock");
#endif
}

extern "C" int darwin_uml_enter_guest(void *registers, void *fp_registers,
    unsigned long fp_size, unsigned long generation, unsigned long *tls)
{
    auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    if (!session || !registers || !fp_registers || !tls ||
        fp_size < sizeof(darwin_uml_guest_fp_registers))
        return DARWIN_UML_EVENT_FATAL;

    auto &regs = *static_cast<darwin_uml_guest_registers *>(registers);
    auto &fp = *static_cast<darwin_uml_guest_fp_registers *>(fp_registers);
    auto *state = session->execution();
    if (!state)
        return DARWIN_UML_EVENT_FATAL;
    auto &cpu = state->registers;
    if (const auto fault = load_x86_cpu(cpu, regs, fp)) {
        uml::runtime::X86RunResult run{};
        run.execution.reason = uml::cpu::ExitReason::breakpoint;
        run.execution.syndrome = fault.vector;
        run.error_code = static_cast<std::int32_t>(fault.error);
        return finish_x86_run(regs, fp, false, cpu, false, run);
    }
#ifdef UML_OHOS_X86_TSO_PROBE
    const bool shared = (regs.dispatch_flags & DARWIN_UML_DISPATCH_MM_SHARED) != 0;
    if (!session->note_mm_shared(generation, shared, cpu.rip))
        return DARWIN_UML_EVENT_FATAL;
#endif

    const bool stepping = (cpu.rflags & x86_64::rflags_trap) != 0;
#if DARWIN_UML_X86_64_JIT
    if (uml::runtime::x86_jit_available()) {
        const bool mm_shared = (regs.dispatch_flags & DARWIN_UML_DISPATCH_MM_SHARED) != 0;
        auto run = uml::runtime::run_x86_jit(cpu, state->memory, state->fex,
            generation, stepping ? 1 : dispatch_budget, state->interrupt, mm_shared);
        return finish_x86_run(regs, fp, session->stop.load(std::memory_order_acquire), cpu, stepping, run);
    }
#endif
    auto run = uml::runtime::run_x86_gadgets(cpu, state->memory, state->executor,
        state->checked_executors, generation, stepping ? 1 : dispatch_budget, stepping,
        state->interrupt);
    return finish_x86_run(regs, fp, session->stop.load(std::memory_order_acquire), cpu, stepping, run);
}

extern "C" const char *darwin_uml_guest_cpu_model_name(void)
{
    return uml::cpu::guest_cpu_model_name_storage;
}
