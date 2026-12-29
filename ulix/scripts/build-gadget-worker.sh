#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the Ulix AArch64 gadget worker through the shared worker entry.
#
# Usage:
#   bash ulix/scripts/build-gadget-worker.sh KERNARIUM_CHECKOUT NDK WORK_DIR \
#       KERNEL_CONTRACT VIRGL_PREFIX SLIRP_PREFIX [CMAKE_ARG...]
#
# KERNARIUM_CHECKOUT  Git checkout whose pinned revision prepare-source.sh reads
# NDK                 HarmonyOS NDK root (contains build/cmake)
# WORK_DIR            Build root; prepared source goes to WORK_DIR/source,
#                     the worker to WORK_DIR/worker/libuml_shell_worker.so
# KERNEL_CONTRACT     vmlinux.contract produced with the desktop kernel
# VIRGL_PREFIX        Venus-capable virglrenderer prefix
# SLIRP_PREFIX        libslirp prefix
# CMAKE_ARG           Extra CMake arguments forwarded after -- to the entry
#
# The shared entry reads disk, system, network, SMP and hostfs capabilities
# from the kernel contract. Ulix declares Virtio input, audio, vsock, the Venus
# NativeBuffer image capability and a two-CPU build-time default here. The
# wrapper checks the worker's launch marker against the shared contract.
# AArch32 is required by the Waydroid Android image (zygote64_32 and the vendor
# BoringSSL self-test run 32-bit early-init services); the ARM64 UML kernel
# refuses 32-bit ELF unless the engine advertises compat HWCAPs.
set -euo pipefail

if (( $# < 6 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT NDK WORK_DIR KERNEL_CONTRACT VIRGL_PREFIX SLIRP_PREFIX [CMAKE_ARG...]\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
kernarium=$(realpath -- "$1")
ndk=$(realpath -- "$2")
work=$(realpath -m -- "$3")
contract=$(realpath -- "$4")
virgl=$(realpath -- "$5")
slirp=$(realpath -- "$6")
shift 6

if ! git -C "$kernarium" rev-parse --git-dir >/dev/null 2>&1; then
    printf 'Kernarium checkout not found: %s\n' "$kernarium" >&2
    exit 1
fi
if [[ ! -f $contract ]]; then
    printf 'Kernel contract not found: %s\n' "$contract" >&2
    exit 1
fi
if [[ ! -d $virgl/lib || ! -d $slirp/lib ]]; then
    printf 'Renderer or network prefix is incomplete\n' >&2
    exit 1
fi

printf '[ulix-worker] building the gadget worker in %s\n' "$work"
if (( $# > 0 )); then
    bash "$root/runtime/worker/build-worker.sh" "$kernarium" "$ndk" "$work" "$contract" \
        --engine=gadget --renderer=venus \
        --feature=virtio-input --feature=audio --feature=vsock --feature=arm64-tbi \
        --feature=aarch32 \
        --smp-cpus=2 --native-buffer-image \
        --virgl-prefix="$virgl" --slirp-prefix="$slirp" -- "$@"
else
    bash "$root/runtime/worker/build-worker.sh" "$kernarium" "$ndk" "$work" "$contract" \
        --engine=gadget --renderer=venus \
        --feature=virtio-input --feature=audio --feature=vsock --feature=arm64-tbi \
        --feature=aarch32 \
        --smp-cpus=2 --native-buffer-image \
        --virgl-prefix="$virgl" --slirp-prefix="$slirp"
fi

worker="$work/worker/libuml_shell_worker.so"
if [[ ! -f $worker ]]; then
    printf 'Missing worker artifact: %s\n' "$worker" >&2
    exit 1
fi
launch=$(bash "$root/runtime/session/launch-contract.sh")
worker_launch=$(sed -n 's/^launch_sha256=//p' "$work/worker-contract.txt")
if [[ $worker_launch != "$launch" ]]; then
    printf 'Worker launch contract does not match the current tree (%s)\n' "$launch" >&2
    exit 1
fi
imports=$(sed -n 's/^imports_sha256=//p' "$work/worker-contract.txt")
printf '[ulix-worker] built %s\n' "$worker"
printf '[ulix-worker] kernel imports %s launch %s gadget\n' "$imports" "$launch"
