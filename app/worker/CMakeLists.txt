cmake_minimum_required(VERSION 3.16)
project(uml_shell_worker LANGUAGES C CXX ASM)

include("${CMAKE_CURRENT_SOURCE_DIR}/../../runtime/ohos-native-optimization.cmake")

add_subdirectory(../../runtime/worker uml_worker)
target_sources(uml_shell_worker PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../entry/src/main/cpp/shell_worker.cpp")
target_include_directories(uml_shell_worker PRIVATE ../../runtime)
