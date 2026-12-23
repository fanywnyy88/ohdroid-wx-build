#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s PREPARED_KERNARIUM BUILD_DIR\n' "$0" >&2
    exit 2
fi
dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
runtime=$(realpath -- "$dir/../..")
kernarium="$(realpath -- "$1")/darwin"
out=$2
mkdir -p -- "$out/host-headers/hilog"
cat > "$out/host-headers/hilog/log.h" <<'HEADER'
#pragma once
enum { LOG_APP, LOG_INFO, LOG_WARN, LOG_ERROR };
inline int OH_LOG_Print(int, int, unsigned, const char *, const char *, ...) { return 0; }
HEADER
# The macOS single-argument pthread_setname_np becomes the Linux two-argument
# call; only vhost_user_server.cpp names one.
cat > "$out/host-headers/pthread-name.h" <<'HEADER'
#pragma once
#include <pthread.h>
#define pthread_setname_np(name) pthread_setname_np(pthread_self(), name)
HEADER
mkdir -p -- "$out/host-headers/sys"
# sys/sysctl.h and sysctlbyname are macOS-only; the one caller treats a
# failure as an unknown descriptor cap, so the stub answers "will not say".
cat > "$out/host-headers/sys/sysctl.h" <<'HEADER'
#pragma once
#include <cstddef>
inline int sysctlbyname(const char *, void *, std::size_t *, const void *, std::size_t) { return -1; }
HEADER
compiler=("${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -fsanitize=undefined -fsanitize-undefined-trap-on-error
    -I"$runtime" -I"$kernarium" -I"$kernarium/device/vhost_user"
    # kernarium's descriptor.hpp names the Darwin-only F_SETNOSIGPIPE; no
    # check exercises that flag, so the map onto F_SETFD only has to compile.
    -DF_SETNOSIGPIPE=F_SETFD)
"${compiler[@]}" -I"$kernarium/device/gpu" -I"$out/host-headers" "$dir/gpu_2d_check.cpp" \
    "$runtime/virtio/gpu_2d.cpp" -o "$out/gpu-2d-check"
"${compiler[@]}" "$dir/input_check.cpp" "$runtime/virtio/input.cpp" -o "$out/virtio-input-check"
"$out/gpu-2d-check"
"$out/virtio-input-check"
"${compiler[@]}" -pthread -DUML_OHOS_GPU_SHARED_BACKING=1 "$dir/gpu_backing_check.cpp" \
    "$runtime/memory/gpu_buffer_backing.cpp" "$runtime/memory/posix_backing.cpp" -o "$out/gpu-backing-check"
"$out/gpu-backing-check" "$out"

"${compiler[@]}" -I"$kernarium/device/gpu" "$dir/gpu_fences_check.cpp" \
    "$runtime/virtio/gpu_fences.cpp" -o "$out/gpu-fences-check"
"$out/gpu-fences-check"

tests="$kernarium/../tests/unit"
vhost="$kernarium/device/vhost_user"
# transport_check and the vsock cases link kernarium's Apple-host device
# stack: Darwin syscalls, the single-argument pthread_setname_np, sysctlbyname
# and the Objective-C runtime. Only the Apple host builds them; the checks
# above carry the Linux build's coverage of gpu_2d.cpp and frame_receiver.hpp.
if [[ $(uname -s) == Darwin ]]; then
    "${compiler[@]}" -pthread -Wno-missing-field-initializers -I"$kernarium/device/gpu" -I"$out/host-headers" \
        -include "$out/host-headers/pthread-name.h" \
        -I"$tests/gpu" -I"$tests/require" -I"$tests/scratch" "$dir/transport_check.cpp" \
        "$runtime/virtio/backend.cpp" "$runtime/virtio/gpu_2d.cpp" "$runtime/virtio/gpu_fences.cpp" "$runtime/virtio/input.cpp" \
        "$runtime/memory/posix_backing.cpp" \
        "$vhost/vhost_user_message.cpp" "$vhost/vhost_user_server.cpp" "$vhost/shared_memory_regions.cpp" \
        "$tests/scratch/scratch_directory.cpp" -o "$out/virtio-transport-check"
    timeout 30 "$out/virtio-transport-check"

    vsock="$kernarium/device/vsock"
    for case in connection_table_tests virtio_vsock_device_tests; do
        "${compiler[@]}" -pthread -I"$tests/require" -I"$vsock" "$tests/vsock/$case.cpp" \
            "$vsock/connection_table.cpp" "$vsock/endpoint.cpp" "$vsock/virtio_vsock_device.cpp" \
            "$runtime/virtio/vsock_host_events.cpp" -o "$out/$case"
        timeout 30 "$out/$case"
    done
fi
