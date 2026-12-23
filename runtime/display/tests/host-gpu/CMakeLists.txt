# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.16)
project(UmlHostGpuCheck LANGUAGES C)

add_executable(uml-host-gpu-check host_gpu_check.c)
target_compile_features(uml-host-gpu-check PRIVATE c_std_11)
target_compile_options(uml-host-gpu-check PRIVATE -Wall -Wextra -Werror -Wno-error=unused-command-line-argument)
target_link_libraries(uml-host-gpu-check PRIVATE EGL GLESv3 vulkan)
