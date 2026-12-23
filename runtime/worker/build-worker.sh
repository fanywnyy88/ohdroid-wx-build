#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the shared OHOS UML worker with an explicit engine, renderer and
# device feature set. Kernel capabilities (disk, system, network, SMP, hostfs
# and the guest slice) come from KERNEL_CONTRACT; product-specific device
# choices and the execution engine are explicit.
#
# Usage:
#   bash runtime/worker/build-worker.sh KERNARIUM_CHECKOUT NDK WORK_DIR \
#       KERNEL_CONTRACT --engine=ENGINE --renderer=RENDERER [OPTIONS] \
#       [-- CMAKE_ARG...]
#
# KERNARIUM_CHECKOUT  Git checkout pinned by kernel/mainline-6.18/kernarium.rev
# NDK                 HarmonyOS NDK root (contains build/cmake)
# WORK_DIR            Build root; source goes to WORK_DIR/source unless
#                     --prepared-source is given, the worker to
#                     WORK_DIR/worker/libuml_shell_worker.so
# KERNEL_CONTRACT     vmlinux.contract whose directory also holds vmlinux
#
# --engine=gadget|a64-jit|x86-gadget|x86-fex
# --renderer=none|2d|virgl|venus
# --native-buffer-image       Venus NativeBuffer image capability
# --feature=virtio-input|system-keys|touch|audio|vsock|gnss|battery|camera|aarch32|arm64-tbi
#   virtio-input provides an absolute pointer; touch selects a direct
#   touchscreen instead for guests that consume multitouch contacts.
# --smp-cpus=N                Worker build-time default; defaults to 2
# --virgl-prefix=DIR          Required for virgl and venus; check-prefix.sh
#                             refuses a prefix built from an earlier manifest
#                             or an earlier local patch
# --aot-blob=FILE             Verified AArch64 AOT blob for the gadget engine
# --slirp-prefix=DIR          Required when the kernel contract has network=1
# --x86-math-prefix=DIR       Required for x86-gadget and x86-fex
# --fex-root=DIR              Required for x86-fex
# --prepared-source=DIR       Reuse a prepare-source.sh output
# -- CMAKE_ARG...             Extra CMake arguments
#
# The entry removes WORK_DIR/worker before every build. A changed patch set,
# kernel contract or option cannot be masked by an old worker. On success it
# writes WORK_DIR/worker-contract.txt with the engine, renderer, guest slice,
# kernel contract hash, worker hash, kernel imports and launch marker, and
# for a GPU renderer the renderer prefix's selection and local patch digests.
set -euo pipefail

usage()
{
    printf 'usage: %s KERNARIUM_CHECKOUT NDK WORK_DIR KERNEL_CONTRACT ' "$0" >&2
    printf '%s\n' '--engine=gadget|a64-jit|x86-gadget|x86-fex --renderer=none|2d|virgl|venus [OPTIONS] [-- CMAKE_ARG...]' >&2
}

fail()
{
    printf '[build-worker] %s\n' "$*" >&2
    exit 1
}

if (( $# < 4 )); then
    usage
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
kernarium=$(realpath -e -- "$1") || fail "Kernarium checkout not found: $1"
ndk=$(realpath -e -- "$2") || fail "OHOS NDK not found: $2"
work=$(realpath -m -- "$3")
contract=$(realpath -e -- "$4") || fail "kernel contract not found: $4"
shift 4

engine=
renderer=
native_buffer_image=0
smp_cpus=
virgl_prefix=
renderer_selection=
slirp_prefix=
x86_math_prefix=
fex_root=
prepared_source=
extra=()
features=()

while (( $# > 0 )); do
    case $1 in
        --engine=*) engine=${1#*=}; shift ;;
        --renderer=*) renderer=${1#*=}; shift ;;
        --native-buffer-image) native_buffer_image=1; shift ;;
        --feature=*) features+=("${1#*=}"); shift ;;
        --smp-cpus=*) smp_cpus=${1#*=}; shift ;;
        --virgl-prefix=*) virgl_prefix=${1#*=}; shift ;;
        --aot-blob=*) aot_blob=$(realpath -- "${1#*=}"); shift ;;
        --slirp-prefix=*) slirp_prefix=${1#*=}; shift ;;
        --x86-math-prefix=*) x86_math_prefix=${1#*=}; shift ;;
        --fex-root=*) fex_root=${1#*=}; shift ;;
        --prepared-source=*) prepared_source=${1#*=}; shift ;;
        --) shift; extra=("$@"); break ;;
        *) fail "unknown option: $1" ;;
    esac
done

case $engine in
    gadget|a64-jit) guest=arm64 ;;
    x86-gadget|x86-fex) guest=x86_64 ;;
    *) fail "unknown engine: ${engine:-<empty>}" ;;
esac
case $renderer in
    none|2d|virgl|venus) ;;
    *) fail "unknown renderer: ${renderer:-<empty>}" ;;
esac
if (( native_buffer_image )) && [[ $renderer != venus ]]; then
    fail "--native-buffer-image requires --renderer=venus"
fi
if [[ $engine == a64-jit && $guest != arm64 ]]; then
    fail "the AArch64 JIT requires an arm64 guest contract"
fi
if [[ $engine == x86-fex && $guest != x86_64 ]]; then
    fail "FEXCore requires an x86_64 guest contract"
fi
git -C "$kernarium" rev-parse --git-dir >/dev/null 2>&1 ||
    fail "Kernarium checkout is not a git worktree: $kernarium"
[[ -f $ndk/build/cmake/ohos.toolchain.cmake ]] ||
    fail "OHOS NDK toolchain not found under: $ndk"
[[ -f $contract ]] || fail "missing kernel contract: $contract"
[[ $(basename -- "$contract") == vmlinux.contract ]] ||
    fail "KERNEL_CONTRACT must be named vmlinux.contract: $contract"

kernel_dir=$(dirname -- "$contract")
kernel="$kernel_dir/vmlinux"
[[ -f $kernel ]] || fail "missing vmlinux beside the kernel contract: $kernel"
[[ $(sed -n 's/^format=//p' "$contract") == 2 ]] ||
    fail "unsupported kernel contract format: $contract"
[[ $(sed -n 's/^host_machine=//p' "$contract") == AArch64 ]] ||
    fail "kernel contract host_machine is not AArch64: $contract"
[[ $(sed -n 's/^guest_slice=//p' "$contract") == "$guest" ]] ||
    fail "kernel guest slice does not match $engine ($guest): $contract"

read_capability()
{
    local value
    value=$(sed -n "s/^$1=//p" "$contract")
    [[ $value =~ ^[01]$ ]] || fail "invalid $1 capability in $contract"
    printf '%s\n' "$value"
}
network=$(read_capability network)
smp=$(read_capability smp)

for entry in "$virgl_prefix" "$slirp_prefix" "$x86_math_prefix" "$fex_root" "$prepared_source"; do
    [[ -z $entry || -d $entry ]] || fail "input directory not found: $entry"
done
if [[ -n $virgl_prefix ]]; then virgl_prefix=$(realpath -- "$virgl_prefix"); fi
if [[ -n $slirp_prefix ]]; then slirp_prefix=$(realpath -- "$slirp_prefix"); fi
if [[ -n $x86_math_prefix ]]; then x86_math_prefix=$(realpath -- "$x86_math_prefix"); fi
if [[ -n $fex_root ]]; then fex_root=$(realpath -- "$fex_root"); fi
if [[ -n $prepared_source ]]; then prepared_source=$(realpath -- "$prepared_source"); fi

if [[ $renderer == virgl || $renderer == venus ]]; then
    [[ -n $virgl_prefix ]] || fail "--renderer=$renderer requires --virgl-prefix"
    # The prefix links whatever selection it was built from. One that predates
    # the current manifest or local patches still links, and the difference
    # only shows on a device: refuse it before the worker is built.
    renderer_selection=$(bash "$root/runtime/display/virgl-deps/check-prefix.sh" "$virgl_prefix")
fi
if (( network )) && [[ -z $slirp_prefix ]]; then
    fail "the kernel contract has network=1; --slirp-prefix is required"
fi
if [[ $engine == x86-gadget || $engine == x86-fex ]]; then
    [[ -n $x86_math_prefix ]] || fail "$engine requires --x86-math-prefix"
fi
if [[ $engine == x86-fex ]]; then
    [[ -n $fex_root ]] || fail "x86-fex requires --fex-root"
fi
if (( smp )); then
    [[ -n $smp_cpus ]] || smp_cpus=2
else
    [[ -z $smp_cpus ]] || fail "--smp-cpus requires an SMP kernel contract"
fi

feature_args=()
want_virtio_input=0
want_system_keys=0
want_touch=0
for feature in "${features[@]}"; do
    case $feature in
        virtio-input) want_virtio_input=1; feature_args+=(-DUML_OHOS_VIRTIO_INPUT=ON) ;;
        system-keys) want_system_keys=1; feature_args+=(-DUML_OHOS_INPUT_SYSTEM_KEYS=ON) ;;
        touch) want_touch=1; feature_args+=(-DUML_OHOS_INPUT_TOUCHSCREEN=ON) ;;
        audio) feature_args+=(-DUML_OHOS_VIRTIO_AUDIO=ON) ;;
        vsock) feature_args+=(-DUML_OHOS_VIRTIO_VSOCK=ON) ;;
        gnss) feature_args+=(-DUML_OHOS_VIRTIO_GNSS=ON) ;;
        battery) feature_args+=(-DUML_OHOS_VIRTIO_BATTERY=ON) ;;
        camera) feature_args+=(-DUML_OHOS_VIRTIO_CAMERA=ON) ;;
        aarch32)
            [[ $guest == arm64 ]] || fail "aarch32 requires an arm64 guest contract"
            feature_args+=(-DUML_OHOS_AARCH32=ON)
            ;;
        arm64-tbi) feature_args+=(-DUML_OHOS_ARM64_TBI=ON) ;;
        *) fail "unknown feature: $feature" ;;
    esac
done
if (( want_virtio_input )) && [[ $renderer == none ]]; then
    fail "--feature=virtio-input requires a GPU renderer"
fi
if (( want_touch )) && (( ! want_virtio_input )); then
    fail "--feature=touch requires --feature=virtio-input"
fi
if (( want_system_keys )) && (( ! want_virtio_input )); then
    fail "--feature=system-keys requires --feature=virtio-input"
fi

source_kind=fresh
if [[ -n $prepared_source ]]; then
    locked_revision=$(cat "$root/kernel/mainline-6.18/kernarium.rev")
    [[ $(cat "$prepared_source/.kernarium-revision" 2>/dev/null) == "$locked_revision" ]] ||
        fail "prepared source does not match kernel/mainline-6.18/kernarium.rev"
    source_dir=$prepared_source
    source_kind=prepared
else
    source_dir="$work/source"
    rm -rf -- "$source_dir"
fi
build_dir="$work/worker"
mkdir -p -- "$work"
rm -rf -- "$build_dir"

if [[ $source_kind == fresh ]]; then
    printf '[build-worker] preparing the pinned Kernarium source in %s\n' "$source_dir"
    bash "$root/runtime/kernarium/prepare-source.sh" "$kernarium" "$source_dir"
fi

if [[ $engine == x86-fex ]]; then
    toolchain="$root/runtime/worker/fex-toolchain.cmake"
else
    toolchain="$ndk/build/cmake/ohos.toolchain.cmake"
fi
cmake_args=(
    -S "$root/runtime/worker" -B "$build_dir"
    -DCMAKE_TOOLCHAIN_FILE="$toolchain"
    -DOHOS_ARCH=arm64-v8a
    -DUML_KERNARIUM_SOURCE="$source_dir"
    -DCMAKE_BUILD_TYPE=Release
    -DUML_OHOS_KERNEL_CONTRACT="$contract"
)
case $engine in
    a64-jit) cmake_args+=(-DUML_OHOS_A64_JIT=ON) ;;
    x86-gadget) cmake_args+=(-DUML_OHOS_X86_GUEST=ON) ;;
    x86-fex)
        cmake_args+=(-DUML_OHOS_NDK="$ndk" -DUML_OHOS_FEX_ROOT="$fex_root"
            -DUML_OHOS_X86_GUEST=ON -DUML_OHOS_X86_FEX=ON)
        ;;
esac
if [[ $renderer != none ]]; then
    cmake_args+=(-DUML_OHOS_GPU_2D=ON)
fi
if [[ $renderer == virgl || $renderer == venus ]]; then
    cmake_args+=(-DUML_OHOS_VIRTIO_VIRGL_PREFIX="$virgl_prefix")
fi
if [[ $renderer == venus ]]; then
    cmake_args+=(-DUML_OHOS_VIRTIO_VENUS=ON)
fi
if (( native_buffer_image )); then
    cmake_args+=(-DUML_OHOS_VENUS_NATIVE_BUFFER_IMAGE=ON)
fi
cmake_args+=("${feature_args[@]}")
if [[ -n $smp_cpus ]]; then
    cmake_args+=(-DUML_OHOS_SMP_CPUS="$smp_cpus")
fi
if [[ -n $slirp_prefix ]]; then
    cmake_args+=(-DUML_OHOS_SLIRP_PREFIX="$slirp_prefix")
fi
if [[ -n $x86_math_prefix ]]; then
    cmake_args+=(-DUML_OHOS_X86_MATH_PREFIX="$x86_math_prefix")
fi
cmake_args+=("${extra[@]}")

if [[ -n ${aot_blob:-} ]]; then
    [[ $engine == gadget && $guest == arm64 && -f $aot_blob ]] ||
        fail "--aot-blob requires an existing file and an AArch64 gadget worker"
    cmake_args+=(-DUML_OHOS_AOT_BLOB="$aot_blob")
fi

printf '[build-worker] configuring %s (engine=%s renderer=%s guest=%s)\n' \
    "$build_dir" "$engine" "$renderer" "$guest"
cmake "${cmake_args[@]}"
printf '[build-worker] building uml_shell_worker\n'
cmake --build "$build_dir" --target uml_shell_worker -j"$(nproc)"

worker="$build_dir/libuml_shell_worker.so"
[[ -f $worker ]] || fail "missing worker artifact: $worker"

if [[ $guest == arm64 ]]; then
    if [[ $engine == a64-jit ]]; then
        grep -aq 'UML_A64_ENGINE=jit' "$worker" ||
            fail "worker does not carry the AArch64 JIT engine marker"
    elif grep -aq 'UML_A64_ENGINE=jit' "$worker"; then
        fail "worker carries the AArch64 JIT engine marker; gadget was requested"
    fi
else
    if [[ $engine == x86-fex ]]; then
        grep -aq 'UML_X86_ENGINE=fex' "$worker" ||
            fail "worker does not carry the FEX engine marker"
    elif grep -aq 'UML_X86_ENGINE=fex' "$worker"; then
        fail "worker carries the FEX engine marker; x86 gadget was requested"
    fi
fi

pair_args=(--require-contract "--guest=$guest")
if [[ $renderer != none ]]; then
    pair_args+=("--renderer=$renderer")
fi
if (( native_buffer_image )); then
    pair_args+=(--native-buffer-image)
fi
printf '[build-worker] verifying the kernel and worker pairing\n'
bash "$root/kernel/mainline-6.18/check-shell-pair.sh" "$kernel" "$worker" "${pair_args[@]}"

launch=$(grep -aoE -m1 'UML_LAUNCH_SHA256=[0-9a-f]{64}' "$worker" | cut -d= -f2) ||
    fail "worker has no launch contract marker"
[[ -n $launch ]] || fail "worker has no launch contract marker"
contract_imports=$(sed -n 's/^imports_sha256=//p' "$contract")
{
    printf 'format=1\n'
    printf 'engine=%s\n' "$engine"
    printf 'renderer=%s\n' "$renderer"
    printf 'guest=%s\n' "$guest"
    printf 'kernel_contract_sha256=%s\n' "$(sha256sum -- "$contract" | cut -d' ' -f1)"
    printf 'kernarium_revision=%s\n' "$(cat "$root/kernel/mainline-6.18/kernarium.rev")"
    printf 'source=%s\n' "$source_kind"
    printf 'native_buffer_image=%d\n' "$native_buffer_image"
    printf 'worker_sha256=%s\n' "$(sha256sum -- "$worker" | cut -d' ' -f1)"
    printf 'imports_sha256=%s\n' "$contract_imports"
    sed -n '/^bridge_abi_version=\|^bridge_abi_fingerprint=/p' "$contract"
    printf 'launch_sha256=%s\n' "$launch"
    if [[ -n $renderer_selection ]]; then
        printf '%s\n' "$renderer_selection" | sed 's/^/renderer_/'
    fi
} > "$work/worker-contract.txt"
printf '[build-worker] built %s\n' "$worker"
printf '[build-worker] engine=%s renderer=%s guest=%s imports=%s launch=%s\n' \
    "$engine" "$renderer" "$guest" "$contract_imports" "$launch"
if [[ -n $renderer_selection ]]; then
    printf '[build-worker] renderer prefix %s\n' "${renderer_selection//$'\n'/ }"
fi
