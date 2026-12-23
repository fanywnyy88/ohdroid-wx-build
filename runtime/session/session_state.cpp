// SPDX-License-Identifier: GPL-2.0-or-later
#include "session_state.h"
#if defined(UML_OHOS_X86_TSO_PROBE) || defined(UML_OHOS_A64_JIT)
#include <hilog/log.h>
#endif

#if !DARWIN_UML_X86_64_USERSPACE_ONLY
#include "a64_host.h"
#include "cpu/arm64/engine_adapters.hpp"
#endif
#include "uml_darwin_host.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/eventfd.h>

namespace uml::ohos {

std::atomic<SessionState *> active_session{};

// The worker thread's progress marker between launch and exit. The exit
// report prints it (worker_run.cpp), so an error names the step that
// returned it even where only ERROR lines reach the log. One worker runs in
// a process at a time, and its launcher thread is the only writer. Declared
// by its two callers rather than in session_state.h, which the launch
// contract hashes for the ABI it defines.
namespace {
std::atomic<const char *> worker_stage_name{"request"};
}

} // namespace uml::ohos

extern "C" __attribute__((visibility("hidden"))) const char *uml_ohos_worker_stage(void) noexcept
{
    return uml::ohos::worker_stage_name.load(std::memory_order_relaxed);
}

extern "C" __attribute__((visibility("hidden"))) void uml_ohos_set_worker_stage(
    const char *stage) noexcept
{
    if (stage != nullptr)
        uml::ohos::worker_stage_name.store(stage, std::memory_order_relaxed);
}

namespace uml::ohos {

#ifdef UML_OHOS_X86_TSO_PROBE
bool SessionState::note_mm_shared(unsigned long generation, bool shared, std::uint64_t rip) noexcept
{
    try {
        const std::lock_guard lock(mm_shared_mutex);
        auto &observed = mm_shared[generation];
        if (observed == shared)
            return true;
        observed = shared;
        // Keep Kernarium's trace format and start each address space unshared.
        return OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLX86",
            "uml-x86 mm-shared generation=%{public}lu shared=%{public}d rip=0x%{public}llx",
            generation, shared ? 1 : 0, static_cast<unsigned long long>(rip)) >= 0;
    } catch (...) {
        return false;
    }
}
#endif

GuestExecution *SessionState::execution() noexcept
{
    // Each fixed native carrier owns one slot until the kernel joins it.
    auto &slot = execution_slots[uml_ohos_carrier_cpu()];
    if (slot)
        return slot.get();
    try {
        auto state = std::make_unique<GuestExecution>();
#if !DARWIN_UML_X86_64_USERSPACE_ONLY
        const auto *caps = a64_host_capabilities();
        if (!caps)
            return nullptr;
        const cpu::EngineConfiguration configuration{.host_capabilities = *caps};
#ifdef UML_OHOS_A64_JIT
        const char *policy = std::getenv("UML_OHOS_A64_ENGINE");
        const bool force_gadget = policy != nullptr && std::strcmp(policy, "gadget") == 0;
        const bool force_jit = policy != nullptr && std::strcmp(policy, "jit") == 0;
        const char *fallback_reason = "jit-memory-unavailable";
        if (!force_gadget && cpu::arm64::detail::native_jit_engine_available()) {
            try {
                state->engine = cpu::arm64::detail::make_jit_engine(configuration);
                if (state->engine) {
                    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLA64",
                        "UML_A64_ENGINE=jit");
                } else {
                    fallback_reason = "jit-executor-unavailable";
                }
            } catch (...) {
                state->engine = nullptr;
                fallback_reason = "jit-engine-construction-failed";
            }
        } else if (force_gadget) {
            fallback_reason = "policy-gadget";
        }
        if (!state->engine) {
            if (force_jit) {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLA64",
                    "UML_A64_ENGINE=unavailable policy=jit reason=%{public}s",
                    fallback_reason);
                return nullptr;
            }
            state->engine = cpu::arm64::detail::make_gadget_engine(configuration);
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLA64",
                "UML_A64_ENGINE=gadget reason=%{public}s", fallback_reason);
        }
#else
        state->engine = cpu::arm64::detail::make_gadget_engine(configuration);
#endif
#endif
        state->interrupt.stop = &stop;
        slot = std::move(state);
        return slot.get();
    } catch (...) {
        return nullptr;
    }
}

void SessionState::request_stop() noexcept
{
    if (stop.exchange(true, std::memory_order_acq_rel))
        return;
    while (eventfd_write(stop_fd, 1) < 0 && errno == EINTR) {}
}

} // namespace uml::ohos

extern "C" int darwin_uml_static_guest_interrupt_sequence(const unsigned int *sequence,
    unsigned int snapshot)
{
    auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    auto *state = session ? session->execution() : nullptr;
    if (!state)
        return -ENOMEM;
    state->interrupt.sequence = sequence;
    state->interrupt.snapshot = snapshot;
    return 0;
}

extern "C" int uml_ohos_console_fd(void)
{
    const auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    return session ? session->console_fd : -1;
}

extern "C" int darwin_uml_stop_fd(void)
{
    const auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    return session == nullptr ? -1 : session->stop_fd;
}

extern "C" int darwin_uml_stop_requested(void)
{
    const auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    return session != nullptr && session->stop.load(std::memory_order_acquire);
}

extern "C" void darwin_uml_guest_shutdown(int kind, const char *)
{
    auto *session = uml::ohos::active_session.load(std::memory_order_acquire);
    if (session != nullptr && (kind == DARWIN_UML_SHUTDOWN_POWER_OFF ||
                              kind == DARWIN_UML_SHUTDOWN_HALT ||
                              kind == DARWIN_UML_SHUTDOWN_RESTART))
        session->shutdown_kind.store(kind, std::memory_order_release);
}
