cmake_minimum_required(VERSION 3.16)
project(ohdroid_terminal LANGUAGES C CXX)

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
include("${root}/runtime/ohos-native-optimization.cmake")
add_subdirectory("${root}/runtime/frontend" uml_frontend)

add_library(ohdroid_terminal SHARED napi_session.cpp napi_adb.cpp napi_adb_bridge.cpp napi_haptics.cpp
    napi_gnss.cpp napi_motion.cpp napi_bluetooth.cpp napi_gamepad.cpp
    "${root}/runtime/gamepad/agp1.cpp")
target_compile_features(ohdroid_terminal PRIVATE cxx_std_17)
target_include_directories(ohdroid_terminal PRIVATE "${root}/runtime")
target_link_libraries(ohdroid_terminal PRIVATE uml_native_frontend libohgame_controller.z.so)
target_link_options(ohdroid_terminal PRIVATE "LINKER:-z,defs")
