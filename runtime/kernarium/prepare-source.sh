#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT NEW_OUTPUT_DIRECTORY\n' "$0" >&2
    exit 2
fi

port_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
revision=$(cat "$port_dir/../../kernel/mainline-6.18/kernarium.rev")
git -C "$1" cat-file -e "$revision^{commit}"
mkdir -- "$2"
git -C "$1" archive "$revision" CMakeLists.txt LICENSE LICENSES darwin/include darwin/memory \
    darwin/cpu darwin/platform/host_capabilities.hpp darwin/runtime/guest_entry.hpp darwin/runtime/aarch32_guest.hpp \
    darwin/runtime/execution_engine.hpp \
    darwin/runtime/native_kernel_layout.hpp darwin/runtime/x86_gadget_runtime.cpp \
    darwin/runtime/x86_gadget_runtime.hpp darwin/runtime/x86_runtime_support.cpp \
    darwin/runtime/x86_runtime_support.hpp darwin/runtime/x86_jit_runtime.cpp \
    darwin/runtime/x86_jit_runtime.hpp darwin/runtime/x86_jit_sync.hpp \
    darwin/device/network/slirp darwin/device/vhost_user darwin/device/vsock darwin/device/gpu/protocol.hpp \
    darwin/device/gpu/deferred_fences.hpp darwin/device/gpu/edid_timing.hpp \
    darwin/device/audio darwin/device/gnss darwin/device/battery darwin/device/camera \
    darwin/device/video/guest_buffers.cpp darwin/device/video/guest_buffers.hpp \
    darwin/device/video/raw_pitch.hpp \
    darwin/platform/camera.hpp darwin/platform/camera_presentation.hpp \
    darwin/platform/camera_still_failure.hpp darwin/platform/camera_authorization.hpp \
    darwin/platform/frame_bytes.hpp \
    darwin/platform/nv12_transform.hpp darwin/platform/nv12_transform.cpp \
    darwin/platform/photo_dimensions.hpp darwin/platform/photo_dimensions.cpp \
    darwin/platform/dng_color.hpp darwin/platform/dng_color.cpp \
    darwin/platform/still_exposure.hpp darwin/platform/still_exposure.cpp \
    darwin/platform/video_stabilization.hpp darwin/platform/video_stabilization.cpp \
    darwin/platform/synthetic_camera \
    kernel/common/video \
    darwin/device/sockets/socket_paths.cpp darwin/device/sockets/socket_paths.hpp \
    darwin/platform/descriptor.hpp darwin/platform/guest_timer_mask.hpp darwin/platform/host_network_path.hpp \
    darwin/platform/host_battery.hpp darwin/platform/graphics_wait_figures.hpp darwin/platform/jit_link_figures.hpp \
    tests/tooling/support/a64_pc_relative.py tests/unit/gpu/gpu_test_support.hpp \
    tests/unit/require tests/unit/scratch tests/unit/vsock |
    tar -x -C "$2"
output_dir=$(cd -- "$2" && pwd -P)
GIT_CEILING_DIRECTORIES="$(dirname -- "$output_dir")" \
    git -C "$output_dir" apply --no-index "$port_dir/posix-mmu.patch" "$port_dir/elf-gadget-bank.patch" \
    "$port_dir/a64-executor.patch" "$port_dir/network-posix.patch" "$port_dir/vhost-posix.patch" "$port_dir/vsock-posix.patch" \
    "$port_dir/gnss-posix.patch" "$port_dir/camera-posix.patch" "$port_dir/a64-aot-ohos.patch"
GIT_CEILING_DIRECTORIES="$(dirname -- "$output_dir")" \
    git -C "$output_dir" apply --no-index "$port_dir/a32-no-sme.patch" "$port_dir/x86-gadget-elf.patch" \
    "$port_dir/x86-gadget-posix.patch" "$port_dir/x86-gadget-host-lse2.patch" \
    "$port_dir/x86-fex-runtime-ohos.patch" "$port_dir/a64-jit-ohos.patch"
printf '%s\n' "$revision" > "$2/.kernarium-revision"
