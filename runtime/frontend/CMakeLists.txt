cmake_minimum_required(VERSION 3.16)

set(runtime "${CMAKE_CURRENT_SOURCE_DIR}/..")
include("${runtime}/ohos-native-optimization.cmake")

add_library(uml_native_frontend STATIC native_frontend.cpp worker_launch.cpp terminal_stream.cpp desktop_session.cpp
    shell_management.cpp text_input.cpp "${runtime}/memory/ram_backing.c" "${runtime}/display/native_window.cpp")
target_include_directories(uml_native_frontend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${runtime}"
    PRIVATE "${runtime}/memory")
target_compile_features(uml_native_frontend PUBLIC cxx_std_17)
target_link_libraries(uml_native_frontend PUBLIC libace_napi.z.so libnative_buffer.so libnative_window.so libhilog_ndk.z.so)
set_target_properties(uml_native_frontend PROPERTIES POSITION_INDEPENDENT_CODE ON)

include("../session/launch_contract.cmake")
uml_launch_contract(uml_native_frontend "${CMAKE_CURRENT_SOURCE_DIR}/../session")
