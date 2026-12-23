enable_language(ASM)

set(arm64 "${kernarium}/cpu/arm64")
option(UML_OHOS_AARCH32 "Build the experimental ARM/Thumb guest path" OFF)
add_library(uml_ohos_a64_bank STATIC
    "${arm64}/code_synchronization.cpp"
    "${arm64}/floating_exception.cpp"
    "${arm64}/fp_environment.cpp"
    "${arm64}/memory_transfer.cpp"
    "${arm64}/native_environment.S"
    "${arm64}/tlb.cpp"
    "${arm64}/gadgets/complex_memory_helpers.cpp"
    "${arm64}/gadgets/engine.S"
    "${arm64}/gadgets/software_crypto_helpers.cpp"
    "${arm64}/gadgets/software_floating_helpers.cpp"
    "${arm64}/gadgets/software_helpers.cpp")
target_link_libraries(uml_ohos_a64_bank PUBLIC uml_ohos_mmu)
target_include_directories(uml_ohos_a64_bank PUBLIC "${kernarium}")
target_compile_features(uml_ohos_a64_bank PUBLIC cxx_std_20)
target_compile_definitions(uml_ohos_a64_bank PUBLIC UML_GADGET_EXECUTION_HISTOGRAM=0
    UML_GADGET_A64_ONLY=$<NOT:$<BOOL:${UML_OHOS_AARCH32}>> UML_GADGET_NO_SME=1)
set(bank_arch armv8.6-a+crc+crypto+sha3+rcpc+i8mm+fp16)
if(UML_OHOS_AARCH32)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(a32 "${arm64}/aarch32")
    set(a32_engine "${arm64}/gadgets/engine")
    set(a32_output "${CMAKE_CURRENT_BINARY_DIR}/aarch32")
    add_custom_command(OUTPUT "${a32_output}/a32_generated.inc" "${a32_output}/a32_forms.hpp"
        COMMAND "${Python3_EXECUTABLE}" -B "${a32_engine}/generate_a32.py"
            --table "${a32}/a32_encodings.hpp" --assembly "${a32_output}/a32_generated.inc"
            --header "${a32_output}/a32_forms.hpp"
        DEPENDS "${a32}/a32_encodings.hpp" "${a32}/a32_encodings.cpp" "${a32_engine}/a32.inc"
            "${a32_engine}/generate_a32.py" "${a32_engine}/a32_simd.py" "${a32_engine}/a32_neon.py"
            "${a32_engine}/a32_structure.py" "${a32_engine}/a32_armv8.py" "${a32_engine}/a32_parallel.py"
        VERBATIM)
    add_custom_target(uml_ohos_a32_forms DEPENDS "${a32_output}/a32_generated.inc" "${a32_output}/a32_forms.hpp")
    add_dependencies(uml_ohos_a64_bank uml_ohos_a32_forms)
    target_include_directories(uml_ohos_a64_bank PRIVATE "${a32_output}")
    string(APPEND bank_arch "+fp16fml")
endif()
set_source_files_properties("${arm64}/gadgets/engine.S" PROPERTIES
    COMPILE_OPTIONS "-march=${bank_arch}")
# memory_transfer.cpp emits CASAL in inline code for FEAT_LSE2. The bank
# also needs LSE for its base exclusive-store completion path.
set_source_files_properties("${arm64}/memory_transfer.cpp" PROPERTIES
    COMPILE_OPTIONS "-march=armv8-a+lse")
set_target_properties(uml_ohos_a64_bank PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(gadget_layout "${CMAKE_CURRENT_LIST_DIR}/a64-bank.ld")
target_link_options(uml_ohos_a64_bank INTERFACE "LINKER:-T,${gadget_layout}"
    "LINKER:--exclude-libs,$<TARGET_FILE_NAME:uml_ohos_a64_bank>" "LINKER:-z,relro,-z,now,-z,text")
set_property(TARGET uml_ohos_a64_bank APPEND PROPERTY INTERFACE_LINK_DEPENDS "${gadget_layout}")

option(UML_BUILD_A64_BANK_CHECK "Link the A64 bank and its signed worker check" OFF)
if(UML_BUILD_A64_BANK_CHECK)
    add_library(uml_a64_bank_check SHARED cpu/a64_bank_check.cpp)
    target_link_libraries(uml_a64_bank_check PRIVATE uml_ohos_a64_bank libhilog_ndk.z.so)
    target_link_options(uml_a64_bank_check PRIVATE "LINKER:-z,defs,--exclude-libs,ALL")
    set_target_properties(uml_a64_bank_check PROPERTIES CXX_VISIBILITY_PRESET hidden)
endif()
