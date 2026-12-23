cmake_minimum_required(VERSION 3.5.0)
project(UMLMinimal LANGUAGES C CXX ASM)

include("${CMAKE_CURRENT_SOURCE_DIR}/../../../../../runtime/ohos-native-optimization.cmake")

set(NATIVERENDER_ROOT_PATH ${CMAKE_CURRENT_SOURCE_DIR})

include_directories(${NATIVERENDER_ROOT_PATH})

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../../runtime uml_runtime)

add_library(entry SHARED napi_init.cpp shell_control.cpp shell_launch.cpp)
target_compile_features(entry PRIVATE cxx_std_17)
target_include_directories(entry PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../runtime)
target_link_libraries(entry PRIVATE libace_napi.z.so libhilog_ndk.z.so)
