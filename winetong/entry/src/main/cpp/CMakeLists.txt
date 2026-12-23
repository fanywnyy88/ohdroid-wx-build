cmake_minimum_required(VERSION 3.16)
project(winetong_session LANGUAGES C CXX)

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
include("${root}/runtime/ohos-native-optimization.cmake")
add_subdirectory("${root}/runtime/frontend" uml_frontend)

add_library(winetong_session SHARED napi_session.cpp)
target_link_libraries(winetong_session PRIVATE uml_native_frontend)
target_link_options(winetong_session PRIVATE "LINKER:-z,defs")

set(disk_config "${root}/winetong/guest/disk-size-mib")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${disk_config}")
file(STRINGS "${disk_config}" disk_size_mib LIMIT_COUNT 1)
if(NOT disk_size_mib MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "Invalid WineTong disk size")
endif()
target_compile_definitions(winetong_session PRIVATE WINETONG_DISK_SIZE_MIB=${disk_size_mib})
target_include_directories(winetong_session PRIVATE "${root}/winetong/guest/ctl")
