# SPDX-License-Identifier: GPL-2.0-or-later
if(NOT EXISTS "${UML_OHOS_AOT_BLOB}")
    message(FATAL_ERROR "AOT blob not found: ${UML_OHOS_AOT_BLOB}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${UML_OHOS_AOT_BLOB}")
file(SHA256 "${UML_OHOS_AOT_BLOB}" aot_blob_sha256)
set(aot_asm "${CMAKE_CURRENT_SOURCE_DIR}/kernarium/a64-aot-blob.S")
set_source_files_properties("${aot_asm}" PROPERTIES
    OBJECT_DEPENDS "${UML_OHOS_AOT_BLOB}"
    COMPILE_DEFINITIONS "UML_AOT_BLOB=\"${UML_OHOS_AOT_BLOB}\"")
# The source-page lookup uses the generator's CRC32C index. The port
# checks HWCAP_CRC32 before using that index.
set_source_files_properties("${arm64}/aot/aot_runtime.cpp" PROPERTIES
    COMPILE_OPTIONS "-march=armv8-a+crc")
target_sources(uml_ohos_a64_executor PRIVATE
    "${aot_asm}"
    "${arm64}/aot/aot_runtime.cpp"
    "${arm64}/aot/aot_cross_access.cpp")
target_compile_definitions(uml_ohos_a64_executor PUBLIC UML_AOT=1
    "UML_OHOS_AOT_BLOB_SHA256=\"${aot_blob_sha256}\"")
target_compile_definitions(uml_ohos_a64_executor PRIVATE
    UML_AOT_DIAGNOSTICS=0 UML_AOT_SHARED_VERDICTS=1)
target_link_libraries(uml_ohos_a64_executor PRIVATE ohcrypto libhilog_ndk.z.so)
