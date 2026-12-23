# SPDX-License-Identifier: GPL-2.0-or-later
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(x86_gadgets "${kernarium}/cpu/x86_64/gadgets")
set(x86_baked "${CMAKE_CURRENT_BINARY_DIR}/x86-baked")
set(x86_generator "${x86_gadgets}/engine/generate_baked.py")
add_custom_command(
    OUTPUT "${x86_baked}/baked_scalar.inc" "${x86_baked}/baked_tail.inc"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${x86_baked}"
    COMMAND "${Python3_EXECUTABLE}" -B "${x86_generator}"
        --output "${x86_baked}/baked_scalar.inc" --tail-output "${x86_baked}/baked_tail.inc"
    DEPENDS "${x86_generator}"
    VERBATIM)

add_library(uml_ohos_x86_bank STATIC "${x86_gadgets}/engine.S")
set_source_files_properties("${x86_gadgets}/engine.S" PROPERTIES OBJECT_DEPENDS
    "${x86_baked}/baked_scalar.inc;${x86_baked}/baked_tail.inc")
target_include_directories(uml_ohos_x86_bank PRIVATE "${kernarium}" "${x86_baked}")
set_target_properties(uml_ohos_x86_bank PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(x86_layout "${CMAKE_CURRENT_LIST_DIR}/x86-bank.ld")
target_link_options(uml_ohos_x86_bank INTERFACE "LINKER:-T,${x86_layout}" "LINKER:-z,relro,-z,now,-z,text")
set_property(TARGET uml_ohos_x86_bank APPEND PROPERTY INTERFACE_LINK_DEPENDS "${x86_layout}")

if(UML_OHOS_X86_GUEST)
    set(UML_OHOS_X86_MATH_PREFIX "" CACHE PATH "OHOS build of Kernarium's SoftFloat and Cephes dependencies")
    foreach(archive libsoftfloat_3e.a libcephes_128bit.a)
        if(NOT EXISTS "${UML_OHOS_X86_MATH_PREFIX}/lib/${archive}")
            message(FATAL_ERROR "Missing ${archive} in UML_OHOS_X86_MATH_PREFIX")
        endif()
    endforeach()

    set(x86_cpu "${kernarium}/cpu/x86_64")
    add_library(uml_ohos_x86_executor STATIC
        "${x86_cpu}/code_page_registry.cpp"
        "${x86_cpu}/cpuid.cpp"
        "${x86_cpu}/cpu_state.cpp"
        "${x86_cpu}/decoder.cpp"
        "${x86_cpu}/fp_model.cpp"
        "${x86_cpu}/segments.cpp"
        "${x86_cpu}/split_operand_lock.cpp"
        "${x86_cpu}/timestamp.cpp"
        "${x86_gadgets}/exception_checks.cpp"
        "${x86_gadgets}/executor.cpp"
        "${x86_gadgets}/native_builder.cpp"
        "${x86_gadgets}/native_memory.cpp"
        "${x86_gadgets}/program.cpp"
        "${x86_gadgets}/translation_space.cpp"
        "${x86_gadgets}/x87_math.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/x86-guest-sampler-disabled.cpp"
        "${kernarium}/runtime/x86_gadget_runtime.cpp"
        "${kernarium}/runtime/x86_runtime_support.cpp")
    set_target_properties(uml_ohos_x86_executor PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(uml_ohos_x86_executor PUBLIC "${kernarium}"
        PRIVATE "${UML_OHOS_X86_MATH_PREFIX}/include")
    target_compile_definitions(uml_ohos_x86_executor PUBLIC UML_GADGET_CACHE_CENSUS=0
        UML_GADGET_CACHE_SLOTS=262144 UML_GADGET_RESIDENT_GENERATIONS=8
        PRIVATE FEXCORE_PRESERVE_ALL_ATTR= FEXCORE_HAS_PRESERVE_ALL_ATTR=0 SOFTFLOAT_FAST_INT64=1)
    target_link_libraries(uml_ohos_x86_executor PUBLIC uml_ohos_mmu uml_ohos_x86_bank
        PRIVATE "${UML_OHOS_X86_MATH_PREFIX}/lib/libcephes_128bit.a"
        "${UML_OHOS_X86_MATH_PREFIX}/lib/libsoftfloat_3e.a")
    if(NOT UML_NDK_HAS_STD_PMR)
        target_compile_definitions(uml_ohos_x86_executor PUBLIC UML_GADGET_EXPERIMENTAL_PMR=1)
        target_link_libraries(uml_ohos_x86_executor PRIVATE c++experimental)
    endif()
endif()
