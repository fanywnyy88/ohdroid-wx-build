# SPDX-License-Identifier: GPL-2.0-or-later
#
# The AArch64 JIT executor from the pinned Kernarium checkout.
#
# The upstream target compiles the AArch32 compiler and the SME transition
# assembly beside the A64 engine. This build carries the A64 engine and the
# upstream SME compiler sources, but not the A32 compiler or
# jit_sme_transition.S:
#
#   - AArch32 JIT execution is outside the first port. engine_adapter.cpp is
#     built with UML_ARM64_JIT_AARCH32=0, which removes its A32 entry; an
#     AArch32 guest entry fails in a JIT worker, and AArch32 configurations
#     keep the gadget worker.
#   - The API 26 NDK assembler (Clang 15) rejects the SME and SVE
#     instructions in jit_sme_transition.S. a64-jit-sme-stubs.cpp provides
#     the three entry points and traps if a translation ever selects them.
#     Target devices do not advertise SME.
#
# Everything else is the upstream product source list, minus tests. The
# C++20 library calls the OHOS libc++ does not provide are rewritten by
# a64-jit-ohos.patch in prepare-source.sh.
if(NOT UML_OHOS_A64_JIT)
    return()
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "OHOS" OR NOT OHOS_ARCH STREQUAL "arm64-v8a" OR
        UML_OHOS_X86_GUEST OR NOT UML_KERNARIUM_SOURCE)
    message(FATAL_ERROR "The AArch64 JIT requires the prepared Kernarium A64 guest on OHOS arm64")
endif()
if(UML_OHOS_AARCH32)
    message(FATAL_ERROR "The first AArch64 JIT build does not include the AArch32 path")
endif()

set(jit "${arm64}/jit")
add_library(uml_ohos_a64_jit STATIC
    "${arm64}/detail/sm0_spill.cpp"
    "${jit}/engine_adapter.cpp"
    "${jit}/jit_arena.cpp"
    "${jit}/jit_cache_geometry.cpp"
    "${jit}/jit_compiler_families.cpp"
    "${jit}/jit_compiler_simd_arithmetic.cpp"
    "${jit}/jit_emitter.cpp"
    "${jit}/jit_executor_cache.cpp"
    "${jit}/jit_executor_execution.cpp"
    "${jit}/jit_executor_lifecycle.cpp"
    "${jit}/jit_executor_linking.cpp"
    "${jit}/jit_executor_pool.cpp"
    "${jit}/jit_executor_v2.cpp"
    "${jit}/jit_linking.cpp"
    "${jit}/jit_memory_preparation.cpp"
    "${jit}/jit_publication_state.cpp"
    "${jit}/jit_semantic_atomic.cpp"
    "${jit}/jit_semantic_classes.cpp"
    "${jit}/jit_semantic_load_store.cpp"
    "${jit}/jit_semantic_memory.cpp"
    "${jit}/jit_semantic_reservation.cpp"
    "${jit}/jit_semantic_sme.cpp"
    "${jit}/jit_a32_frame.S"
    "${jit}/jit_tlb_translate.S"
    "${jit}/v2/v2_compiler.cpp"
    "${jit}/v2/v2_cssc.cpp"
    "${jit}/v2/v2_exclusive.cpp"
    "${jit}/v2/v2_fixups.cpp"
    "${jit}/v2/v2_fp.cpp"
    "${jit}/v2/v2_indirect.cpp"
    "${jit}/v2/v2_memory.cpp"
    "${jit}/v2/v2_mops.cpp"
    "${jit}/v2/v2_patch_table.cpp"
    "${jit}/v2/v2_runtime.cpp"
    "${jit}/v2/v2_system.cpp"
    "${jit}/v2/v2_trampolines.S"
    "${jit}/v2/v2_unit.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/a64-jit-sme-stubs.cpp")
target_compile_features(uml_ohos_a64_jit PUBLIC cxx_std_20)
# The guest's 128-bit atomics lower to CASPAL, and the single-copy helpers
# beside them use CASAL. The host must report LSE, which the gadget bank's
# memory_transfer.cpp already requires on this platform.
set_source_files_properties("${jit}/jit_semantic_reservation.cpp"
    "${jit}/jit_semantic_memory.cpp"
    PROPERTIES COMPILE_OPTIONS "-march=armv8-a+lse")
target_compile_definitions(uml_ohos_a64_jit PRIVATE
    UML_ARM64_JIT_AARCH32=0
    UML_JIT_MEASUREMENT=0
    UML_JIT_RUNTIME_DIAGNOSTICS=0
    UML_MEMORY_ALLOCATION_TESTING=0
    _GNU_SOURCE)
target_link_libraries(uml_ohos_a64_jit PRIVATE
    uml_ohos_jit_memory uml_ohos_mmu uml_ohos_a64_bank)
set_target_properties(uml_ohos_a64_jit PROPERTIES POSITION_INDEPENDENT_CODE ON)
