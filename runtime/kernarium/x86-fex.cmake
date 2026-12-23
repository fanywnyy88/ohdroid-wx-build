# SPDX-License-Identifier: GPL-2.0-or-later
set(UML_OHOS_FEX_ROOT "" CACHE PATH "OHOS FEXCore output from build-x86-fex.sh")
if(NOT UML_NDK_HAS_STD_PMR OR NOT UML_OHOS_FEX_TOOLCHAIN)
    message(FATAL_ERROR "Use runtime/worker/fex-toolchain.cmake for the FEX worker and its libc++ ABI")
endif()

set(fex_src "${UML_OHOS_FEX_ROOT}/source")
set(fex_build "${UML_OHOS_FEX_ROOT}/fex-build")
if(NOT EXISTS "${UML_OHOS_FEX_ROOT}/kernarium.rev")
    message(FATAL_ERROR "Rebuild FEXCore with runtime/kernarium/build-x86-fex.sh")
endif()
file(READ "${UML_OHOS_FEX_ROOT}/kernarium.rev" fex_revision)
if(NOT fex_revision STREQUAL expected_revision)
    message(FATAL_ERROR "The FEXCore prefix does not match the pinned Kernarium dependencies")
endif()
set(fex_archives
    "${fex_build}/FEXCore/Source/libFEXCore.a"
    "${fex_build}/FEXCore/Source/libFEXCore_Base.a"
    "${fex_build}/FEXCore/Source/libJemallocDummy.a"
    "${fex_build}/External/fmt/libfmt.a"
    "${fex_build}/External/xxhash/cmake_unofficial/libxxhash.a"
    "${UML_OHOS_X86_MATH_PREFIX}/lib/libcephes_128bit.a"
    "${UML_OHOS_X86_MATH_PREFIX}/lib/libsoftfloat_3e.a")
foreach(archive IN LISTS fex_archives)
    if(NOT EXISTS "${archive}")
        message(FATAL_ERROR "Missing FEX worker dependency: ${archive}")
    endif()
endforeach()

target_sources(uml_ohos_shell PRIVATE
    cpu/x86_fex_host.cpp
    "${kernarium}/runtime/x86_jit_runtime.cpp"
    "${kernarium}/cpu/x86_64/jit/code_memory.cpp"
    "${kernarium}/cpu/x86_64/jit/fex_engine.cpp"
    "${kernarium}/cpu/x86_64/jit/jit_cache_geometry.cpp"
    "${kernarium}/cpu/x86_64/jit/jit_memory_preparation.cpp"
    "${kernarium}/cpu/x86_64/jit/translated_code_store.cpp")
target_include_directories(uml_ohos_shell PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/cpu")
target_include_directories(uml_ohos_shell SYSTEM PRIVATE
    "${fex_src}/FEXCore/include"
    "${fex_build}/include"
    "${fex_src}/External/fmt/include"
    "${fex_src}/External/unordered_dense/include"
    "${fex_src}/External/xxhash"
    "${fex_src}/CodeEmitter"
    "${fex_src}/FEXHeaderUtils")
target_compile_definitions(uml_ohos_shell PRIVATE DARWIN_UML_X86_64_JIT=1)
set_source_files_properties("${kernarium}/cpu/x86_64/jit/fex_engine.cpp" PROPERTIES
    COMPILE_DEFINITIONS "ARCHITECTURE_arm64=1;FEXCORE_HAS_PRESERVE_ALL_ATTR=0;FEXCORE_PRESERVE_ALL_ATTR=")
target_link_libraries(uml_ohos_shell PRIVATE uml_ohos_jit_memory ohcrypto
    "-Wl,--start-group" ${fex_archives} "-Wl,--end-group")
