#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the AArch64 JIT shell worker from a pinned Kernarium checkout.
#
#   bash runtime/worker/build-a64-jit-worker.sh KERNARIUM_CHECKOUT NDK WORK_DIR [CMAKE_ARG...]
#
# KERNARIUM_CHECKOUT  Git checkout whose pinned revision prepare-source.sh reads
# NDK                 HarmonyOS NDK root, the directory containing build/cmake
# WORK_DIR            Build root; prepared source goes to WORK_DIR/source
# CMAKE_ARG           Extra -D options, such as the Ulix graphics and network
#                     prefixes or UML_OHOS_KERNEL_CONTRACT. An SMP kernel
#                     contract also needs -DUML_OHOS_SMP_KERNEL=ON and
#                     -DUML_OHOS_SMP_CPUS=N; Ulix uses 2.
#
# Artifact: WORK_DIR/worker-jit/libuml_shell_worker.so
#
# The script prepares the Kernarium snapshot once, configures the worker with
# UML_OHOS_A64_JIT=ON, builds it, and rejects a worker without the JIT-only
# engine marker. Remove WORK_DIR to repeat the whole chain from scratch.
set -euo pipefail

if (( $# < 3 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT NDK WORK_DIR [CMAKE_ARG...]\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
kernarium=$(realpath -- "$1")
ndk=$(realpath -- "$2")
work=$(realpath -m -- "$3")
shift 3
if ! git -C "$kernarium" rev-parse --git-dir >/dev/null 2>&1; then
    printf 'Kernarium checkout not found: %s\n' "$kernarium" >&2
    exit 1
fi
if [[ ! -f "$ndk/build/cmake/ohos.toolchain.cmake" ]]; then
    printf 'OHOS NDK toolchain not found under: %s\n' "$ndk" >&2
    exit 1
fi

source_dir="$work/source"
build_dir="$work/worker-jit"
mkdir -p -- "$work"
# Re-prepare every run so a changed patch set cannot be masked by an old tree.
rm -rf -- "$source_dir"
printf 'Preparing the pinned Kernarium source in %s\n' "$source_dir"
bash "$root/runtime/kernarium/prepare-source.sh" "$kernarium" "$source_dir"

printf 'Configuring the AArch64 JIT worker in %s\n' "$build_dir"
cmake -S "$root/runtime/worker" -B "$build_dir" \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" \
    -DOHOS_ARCH=arm64-v8a \
    -DUML_KERNARIUM_SOURCE="$source_dir" \
    -DCMAKE_BUILD_TYPE=Release \
    -DUML_OHOS_A64_JIT=ON "$@"

printf 'Building uml_shell_worker\n'
cmake --build "$build_dir" --target uml_shell_worker -j"$(nproc)"

worker="$build_dir/libuml_shell_worker.so"
if [[ ! -f "$worker" ]]; then
    printf 'Missing worker artifact: %s\n' "$worker" >&2
    exit 1
fi
if ! grep -aq 'UML_A64_ENGINE=jit' "$worker"; then
    printf 'Worker does not carry the AArch64 JIT engine marker: %s\n' "$worker" >&2
    exit 1
fi
printf 'Built AArch64 JIT worker: %s\n' "$worker"
