cmake_minimum_required(VERSION 3.16)
project(ulix_terminal LANGUAGES C CXX)

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
include("${root}/runtime/ohos-native-optimization.cmake")
add_subdirectory("${root}/runtime/frontend" uml_frontend)

add_library(ulix_terminal SHARED napi_session.cpp "${root}/runtime/worker/disk_image.cpp")
file(STRINGS "${root}/ulix/guest/disk-size-mib" ulix_disk_size_mib LIMIT_COUNT 1)
target_compile_definitions(ulix_terminal PRIVATE ULIX_DISK_SIZE_MIB=${ulix_disk_size_mib})
target_include_directories(ulix_terminal PRIVATE "${root}/runtime/worker")
target_link_libraries(ulix_terminal PRIVATE uml_native_frontend z)
target_link_options(ulix_terminal PRIVATE "LINKER:-z,defs")
