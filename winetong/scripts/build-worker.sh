#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build a WineTong x86 worker through the shared worker entry.
#
# Usage:
#   bash winetong/scripts/build-worker.sh KERNARIUM_CHECKOUT NDK WORK_DIR \
#       KERNEL_CONTRACT VIRGL_PREFIX SLIRP_PREFIX X86_MATH_PREFIX \
#       gadget|fex [--fex-root=DIR] [-- CMAKE_ARG...]
#
# KERNARIUM_CHECKOUT  Git checkout pinned by kernel/mainline-6.18/kernarium.rev
# NDK                 HarmonyOS NDK root (contains build/cmake)
# WORK_DIR            Build root; the worker lands in
#                     WORK_DIR/worker/libuml_shell_worker.so
# KERNEL_CONTRACT     x86_64 vmlinux.contract from winetong/kernel/desktop.tsv
# VIRGL_PREFIX        Venus-capable virglrenderer prefix
# SLIRP_PREFIX        libslirp prefix
# X86_MATH_PREFIX     SoftFloat/Cephes prefix from build-x86-math.sh
# gadget|fex          x86 gadget worker, or the FEXCore worker
# --fex-root=DIR      Required for fex; output of build-x86-fex.sh
# -- CMAKE_ARG...     Extra CMake arguments
#
# Kernel disk, system, network, SMP and hostfs capabilities come from the
# contract. The product declares Virtio input, vsock, the Venus NativeBuffer
# image capability and a two-CPU build-time default here. The app still
# chooses the session's actual vCPU count at start.
set -euo pipefail

if (( $# < 8 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT NDK WORK_DIR KERNEL_CONTRACT VIRGL_PREFIX SLIRP_PREFIX X86_MATH_PREFIX gadget|fex [--fex-root=DIR] [-- CMAKE_ARG...]\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
kernarium=$(realpath -- "$1")
ndk=$(realpath -- "$2")
work=$(realpath -m -- "$3")
contract=$(realpath -- "$4")
virgl=$(realpath -- "$5")
slirp=$(realpath -- "$6")
math=$(realpath -- "$7")
engine=$8
shift 8

fex_root=
extra=()
while (( $# > 0 )); do
    case $1 in
        --fex-root=*) fex_root=${1#*=}; shift ;;
        --) shift; extra=("$@"); break ;;
        *) printf 'unknown option: %s\n' "$1" >&2; exit 2 ;;
    esac
done

case $engine in
    gadget|fex) ;;
    *) printf 'Unknown WineTong engine: %s\n' "$engine" >&2; exit 2 ;;
esac
if [[ $engine == fex ]]; then
    [[ -n $fex_root ]] || { printf 'FEX requires --fex-root=DIR\n' >&2; exit 2; }
    worker_engine=x86-fex
else
    worker_engine=x86-gadget
fi
for directory in "$kernarium" "$ndk" "$virgl" "$slirp" "$math"; do
    [[ -d $directory ]] || { printf 'Missing input directory: %s\n' "$directory" >&2; exit 1; }
done
if [[ -n $fex_root ]]; then
    fex_root=$(realpath -- "$fex_root")
    [[ -d $fex_root ]] || { printf 'Missing FEX root: %s\n' "$fex_root" >&2; exit 1; }
fi

entry_args=(
    "$kernarium" "$ndk" "$work" "$contract"
    "--engine=$worker_engine" --renderer=venus --native-buffer-image
    --feature=virtio-input --feature=audio --feature=vsock --feature=arm64-tbi
    --smp-cpus=2
    "--virgl-prefix=$virgl" "--slirp-prefix=$slirp" "--x86-math-prefix=$math"
)
if [[ -n $fex_root ]]; then
    entry_args+=("--fex-root=$fex_root")
fi
if (( ${#extra[@]} > 0 )); then
    entry_args+=(-- "${extra[@]}")
fi

printf '[winetong-worker] building %s worker in %s\n' "$engine" "$work"
bash "$root/runtime/worker/build-worker.sh" "${entry_args[@]}"
worker="$work/worker/libuml_shell_worker.so"
[[ -f $worker ]] || { printf 'Missing worker artifact: %s\n' "$worker" >&2; exit 1; }
printf '[winetong-worker] built %s\n' "$worker"
