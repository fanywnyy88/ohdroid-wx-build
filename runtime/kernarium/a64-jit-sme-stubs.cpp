// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The first OHOS AArch64 JIT build carries the upstream compiler's SME paths
 * but not jit_sme_transition.S: the API 26 NDK assembler (Clang 15) rejects
 * the SME and SVE instructions that file encodes. The target devices do not
 * advertise SME, so no translation selects a streaming mode. These stubs make
 * an unexpected selection fatal instead of returning with streaming mode
 * unchanged.
 *
 * Replace this file with the upstream assembly when the JIT build moves to a
 * toolchain that assembles SME and a device that reports it.
 */
#include "cpu/arm64/jit/jit_sme_transition.hpp"

namespace {

[[noreturn]] void unsupported_sme_transition() noexcept
{
    __builtin_trap();
}

} // namespace

extern "C" void uml_arm64_jit_sme_enter() noexcept
{
    unsupported_sme_transition();
}

extern "C" void uml_arm64_jit_sme_leave() noexcept
{
    unsupported_sme_transition();
}

extern "C" void uml_arm64_jit_tlb_translate_streaming() noexcept
{
    unsupported_sme_transition();
}
