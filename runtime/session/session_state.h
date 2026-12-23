// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "carrier_signals.h"
#include "memory/static_guest_memory.hpp"
#if DARWIN_UML_X86_64_USERSPACE_ONLY
#include "runtime/x86_gadget_runtime.hpp"
#if DARWIN_UML_X86_64_JIT
#include "runtime/x86_jit_runtime.hpp"
#endif
#else
#include "cpu/engine.hpp"
#endif

#include <array>
#include <atomic>
#include <memory>
#ifdef UML_OHOS_X86_TSO_PROBE
#include <cstdint>
#include <mutex>
#include <unordered_map>
#endif

namespace uml::ohos {

struct GuestExecution final {
    memory::StaticGuestMemory memory;
    cpu::InterruptToken interrupt{};
#if DARWIN_UML_X86_64_USERSPACE_ONLY
    cpu::x86_64::CpuState registers{};
    cpu::x86_64::gadgets::Executor executor{};
    runtime::X86CheckedExecutors checked_executors{};
#if DARWIN_UML_X86_64_JIT
    runtime::X86JitEngine fex;
#endif
#else
    cpu::arm64::CpuState registers{};
    std::unique_ptr<cpu::CpuEngine> engine;
#endif
};

struct SessionState final {
    int stop_fd;
    int console_fd;
    std::atomic_bool stop{};
    std::atomic_int shutdown_kind{};
    std::array<std::unique_ptr<GuestExecution>, UML_OHOS_MAX_CARRIERS> execution_slots{};
    void *network{};
#ifdef UML_OHOS_X86_TSO_PROBE
    std::mutex mm_shared_mutex{};
    std::unordered_map<unsigned long, bool> mm_shared{};
    bool note_mm_shared(unsigned long generation, bool shared, std::uint64_t rip) noexcept;
#endif

    GuestExecution *execution() noexcept;
    void request_stop() noexcept;
};

// The launcher publishes before entry and withdraws after all carriers join.
extern std::atomic<SessionState *> active_session;
int verify_guest_abi(SessionState &session);
#if DARWIN_UML_X86_64_USERSPACE_ONLY
void log_x86_execution_engine() noexcept;
#endif

} // namespace uml::ohos

extern "C" int uml_ohos_console_fd(void);
extern "C" int darwin_uml_static_guest_interrupt_sequence(const unsigned int *sequence,
    unsigned int snapshot);
