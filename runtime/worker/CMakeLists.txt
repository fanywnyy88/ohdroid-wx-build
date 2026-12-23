cmake_minimum_required(VERSION 3.16)
project(uml_shell_worker LANGUAGES C CXX ASM)

include("../ohos-native-optimization.cmake")
add_subdirectory(.. uml_runtime)
if(NOT TARGET uml_ohos_shell)
    message(FATAL_ERROR "The shell worker needs OHOS arm64 and a prepared UML_KERNARIUM_SOURCE")
endif()

add_library(uml_shell_worker SHARED worker_run.cpp disk_image.cpp)
target_include_directories(uml_shell_worker PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${UML_KERNARIUM_SOURCE}/darwin/include")
target_compile_features(uml_shell_worker PRIVATE cxx_std_20)
target_link_libraries(uml_shell_worker PRIVATE uml_ohos_shell libhilog_ndk.z.so z)
target_link_options(uml_shell_worker PRIVATE "LINKER:-z,defs,--exclude-libs,ALL")
set_target_properties(uml_shell_worker PROPERTIES CXX_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

set(renderer none)
if(UML_OHOS_VIRTIO_VENUS)
    set(renderer venus)
elseif(UML_OHOS_VIRTIO_VIRGL_PREFIX)
    set(renderer virgl)
elseif(UML_OHOS_GPU_2D)
    set(renderer 2d)
endif()
target_compile_definitions(uml_shell_worker PRIVATE "UML_WORKER_RENDERER=\"${renderer}\"")
if(UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE)
    target_compile_definitions(uml_shell_worker PRIVATE UML_WORKER_NATIVE_BUFFER_IMAGE=1)
endif()

include("../session/launch_contract.cmake")
uml_launch_contract(uml_shell_worker "${CMAKE_CURRENT_SOURCE_DIR}/../session")
