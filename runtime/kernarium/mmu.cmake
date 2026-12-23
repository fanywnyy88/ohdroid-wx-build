enable_language(CXX)

file(READ "${UML_KERNARIUM_SOURCE}/.kernarium-revision" prepared_revision)
file(READ "${CMAKE_CURRENT_LIST_DIR}/../../kernel/mainline-6.18/kernarium.rev" expected_revision)
if(NOT prepared_revision STREQUAL expected_revision)
    message(FATAL_ERROR "The Kernarium runtime source does not match the pinned kernel ABI")
endif()

set(kernarium "${UML_KERNARIUM_SOURCE}/darwin")
if(UML_OHOS_KERNEL_CONTRACT)
    set(abi_header "${kernarium}/include/uml_darwin_abi_identity.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${abi_header}")
    file(STRINGS "${abi_header}" bridge_identity REGEX "^#define DARWIN_UML_ABI_")
    if(NOT "#define DARWIN_UML_ABI_VERSION ${UML_KERNEL_BRIDGE_ABI_VERSION}U" IN_LIST bridge_identity OR
            NOT "#define DARWIN_UML_ABI_FINGERPRINT ${UML_KERNEL_BRIDGE_ABI_FINGERPRINT}ULL" IN_LIST bridge_identity)
        message(FATAL_ERROR "Kernel and runtime bridge ABI do not match")
    endif()
endif()
add_library(uml_ohos_mmu STATIC
    memory/memory_bridge.cpp
    memory/posix_backing.cpp
    "${kernarium}/memory/domain_heap.cpp"
    "${kernarium}/memory/static_guest_memory.cpp"
    "${kernarium}/memory/mmu/address_layout.cpp"
    "${kernarium}/memory/mmu/address_space.cpp"
    "${kernarium}/memory/mmu/code_holders.cpp"
    "${kernarium}/memory/mmu/execution_gate.cpp"
    "${kernarium}/memory/mmu/mapped_backing.cpp")
target_compile_features(uml_ohos_mmu PUBLIC cxx_std_20)
target_compile_definitions(uml_ohos_mmu PUBLIC
    DARWIN_UML_X86_64_GUEST=$<BOOL:${UML_OHOS_X86_GUEST}>
    DARWIN_UML_X86_64_USERSPACE_ONLY=$<BOOL:${UML_OHOS_X86_GUEST}>
    DARWIN_UML_GUEST_PAGE_SIZE=4096 DARWIN_UML_GUEST_PAGE_SHIFT=12
    DARWIN_UML_GUEST_ADDRESS_LIMIT=0x0000800000000000ULL
    DARWIN_UML_NATIVE_ADDRESS_START=0x0000000c00000000ULL
    DARWIN_UML_NATIVE_ADDRESS_END=0x0000000f80000000ULL)
target_compile_definitions(uml_ohos_mmu PRIVATE _GNU_SOURCE UML_MEMORY_ALLOCATION_TESTING=0)
target_include_directories(uml_ohos_mmu
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/memory" "${kernarium}/include"
    PRIVATE "${kernarium}")
target_link_libraries(uml_ohos_mmu PRIVATE uml_ohos_ram_backing)
if(UML_OHOS_X86_GUEST)
    target_sources(uml_ohos_mmu PRIVATE "${kernarium}/memory/mmu/frame_accounting.cpp")
endif()
set_target_properties(uml_ohos_mmu PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The one owner of executable memory on OHOS. The x86 FEXCore worker and the
# AArch64 JIT both link it; gadget-only workers pull nothing from it.
add_library(uml_ohos_jit_memory STATIC memory/jit_memory.cpp)
target_compile_features(uml_ohos_jit_memory PRIVATE cxx_std_20)
target_include_directories(uml_ohos_jit_memory PRIVATE "${kernarium}")
target_compile_definitions(uml_ohos_jit_memory PRIVATE _GNU_SOURCE)
set_target_properties(uml_ohos_jit_memory PROPERTIES POSITION_INDEPENDENT_CODE ON)
option(UML_OHOS_JIT_MEMORY_DENY "Fail the JIT memory probe to verify gadget fallback" OFF)
if(UML_OHOS_JIT_MEMORY_DENY)
    target_compile_definitions(uml_ohos_jit_memory PRIVATE UML_OHOS_JIT_MEMORY_DENY=1)
endif()

option(UML_BUILD_MMU_CHECK "Build the software MMU integration check" OFF)
if(UML_BUILD_MMU_CHECK)
    find_package(Threads REQUIRED)
    if(CMAKE_SYSTEM_NAME STREQUAL "OHOS")
        add_library(uml_mmu_check SHARED memory/mmu_check.cpp)
        target_link_libraries(uml_mmu_check PRIVATE libhilog_ndk.z.so)
    else()
        add_executable(uml_mmu_check memory/mmu_check.cpp)
        enable_testing()
        add_test(NAME uml_mmu_check COMMAND uml_mmu_check)
    endif()
    target_link_libraries(uml_mmu_check PRIVATE uml_ohos_mmu Threads::Threads)
endif()
