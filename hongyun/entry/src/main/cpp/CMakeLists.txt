cmake_minimum_required(VERSION 3.16)
project(hongyun_terminal LANGUAGES C CXX)

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
include("${root}/runtime/ohos-native-optimization.cmake")
add_subdirectory("${root}/runtime/frontend" uml_frontend)

add_library(hongyun_terminal SHARED napi_session.cpp)
target_link_libraries(hongyun_terminal PRIVATE uml_native_frontend)
target_link_options(hongyun_terminal PRIVATE "LINKER:-z,defs")
