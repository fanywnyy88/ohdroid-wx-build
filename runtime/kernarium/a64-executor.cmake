include(CheckCXXSourceCompiles)
include(CMakePushCheckState)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_FLAGS "-std=c++20")
check_cxx_source_compiles([=[
    #include <memory_resource>
    int main() { std::pmr::monotonic_buffer_resource resource; resource.release(); }
]=] UML_NDK_HAS_STD_PMR)
cmake_pop_check_state()

set(gadgets "${arm64}/gadgets")
add_library(uml_ohos_a64_executor STATIC
    cpu/a64_host.cpp
    "${gadgets}/afp_twin.cpp"
    "${gadgets}/engine_adapter.cpp"
    "${gadgets}/executor.cpp"
    "${gadgets}/gadget_memory_selection.cpp"
    "${gadgets}/gadget_scalar_selection.cpp"
    "${gadgets}/gadget_simd_selection.cpp"
    "${gadgets}/guest_sampler_disabled.cpp"
    "${gadgets}/program_builder.cpp"
    "${gadgets}/program_execution.cpp"
    "${gadgets}/scalar_forwarding.cpp")
target_link_libraries(uml_ohos_a64_executor PUBLIC uml_ohos_a64_bank)
if(UML_OHOS_AOT_BLOB)
    include(kernarium/a64-aot.cmake)
endif()
if(UML_OHOS_AARCH32)
    add_dependencies(uml_ohos_a64_executor uml_ohos_a32_forms)
    target_include_directories(uml_ohos_a64_executor PRIVATE "${a32_output}")
    target_compile_definitions(uml_ohos_a64_executor PRIVATE UML_A32_LIBRARY_EXIT_COUNTERS=0)
    set_source_files_properties("${a32}/semantics_armv8_float.cpp" "${a32}/semantics_vector_float.cpp"
        "${a32}/semantics_neon_integer.cpp" "${a32}/semantics_bf16.cpp"
        PROPERTIES COMPILE_OPTIONS "-march=armv8.2-a+fp16")
    set_source_files_properties("${a32}/semantics_crypto.cpp" PROPERTIES COMPILE_OPTIONS "-march=armv8-a+crypto")
    target_sources(uml_ohos_a64_executor PRIVATE
        "${a32}/a32_encodings.cpp" "${a32}/a32_operand_decode.cpp" "${a32}/decode.cpp" "${a32}/form_operation.cpp"
        "${a32}/semantics.cpp" "${a32}/semantics_armv8_float.cpp" "${a32}/semantics_armv8_integer.cpp"
        "${a32}/semantics_bf16.cpp" "${a32}/semantics_control.cpp" "${a32}/semantics_crypto.cpp"
        "${a32}/semantics_integer.cpp" "${a32}/semantics_memory.cpp" "${a32}/semantics_neon_integer.cpp"
        "${a32}/semantics_neon_shift.cpp" "${a32}/semantics_table.cpp" "${a32}/semantics_vector_float.cpp"
        "${a32}/semantics_vector_memory.cpp" "${a32}/semantics_vector_move.cpp"
        "${gadgets}/a32/program_builder_a32.cpp" "${gadgets}/a32/program_builder_a32_vfp.cpp"
        "${gadgets}/a32/program_builder_a32_neon.cpp" "${gadgets}/a32/program_builder_a32_armv8.cpp"
        "${gadgets}/a32/library_helpers.cpp")
endif()
target_include_directories(uml_ohos_a64_executor PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/cpu")
target_compile_definitions(uml_ohos_a64_executor PRIVATE
    UML_GADGET_CACHE_CENSUS=0 UML_GADGET_CACHE_SLOTS=262144
    UML_GADGET_BLOCK_INSTRUCTIONS=64 UML_GADGET_RESIDENT_GENERATIONS=8)
if(NOT UML_NDK_HAS_STD_PMR)
    target_compile_definitions(uml_ohos_a64_executor PUBLIC UML_GADGET_EXPERIMENTAL_PMR=1)
    target_link_libraries(uml_ohos_a64_executor PRIVATE c++experimental)
endif()
set_target_properties(uml_ohos_a64_executor PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_options(uml_ohos_a64_executor INTERFACE
    "LINKER:--exclude-libs,$<TARGET_FILE_NAME:uml_ohos_a64_executor>")

option(UML_BUILD_A64_EXECUTOR_CHECK "Link the A64 executor and its signed worker check" OFF)
if(UML_BUILD_A64_EXECUTOR_CHECK)
    add_library(uml_a64_executor_check SHARED cpu/a64_executor_check.cpp cpu/a64_executor_check.S)
    target_link_libraries(uml_a64_executor_check PRIVATE uml_ohos_a64_executor libhilog_ndk.z.so)
    target_link_options(uml_a64_executor_check PRIVATE "LINKER:-z,defs,--exclude-libs,ALL")
    set_target_properties(uml_a64_executor_check PROPERTIES CXX_VISIBILITY_PRESET hidden)
endif()
