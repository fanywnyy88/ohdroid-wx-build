#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 2 )); then
    printf 'usage: %s VMLINUX WORKER_SO [--require-contract] [--guest=arm64|x86_64] [--renderer=2d|virgl|venus] [--native-buffer-image] [--input=absolute-pointer|touchscreen]\n' "$0" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
contract="$(dirname -- "$1")/vmlinux.contract"
require_contract=0
expected_guest=
renderer=
input=
native_buffer=0
for option in "${@:3}"; do
    case "$option" in
        --require-contract) require_contract=1 ;;
        --guest=arm64|--guest=x86_64) expected_guest=${option#*=}; require_contract=1 ;;
        --renderer=2d|--renderer=virgl|--renderer=venus) renderer=${option#*=} ;;
        --native-buffer-image) native_buffer=1 ;;
        --input=absolute-pointer|--input=touchscreen) input=${option#*=} ;;
        *) printf 'Unknown kernel and worker pairing option: %s\n' "$option" >&2; exit 2 ;;
    esac
done
if (( require_contract )) && [[ ! -f $contract ]]; then
    printf 'Missing kernel contract: %s\n' "$contract" >&2
    exit 1
fi
if [[ -f $contract ]]; then
    kernel_hash=$(sha256sum -- "$1")
    config_hash=$(sha256sum -- "$(dirname -- "$1")/.config")
    if ! grep -Fxq 'format=2' "$contract" ||
        ! grep -Fxq 'host_machine=AArch64' "$contract" ||
        ! grep -Fxq "kernel_sha256=${kernel_hash%% *}" "$contract" ||
        ! grep -Fxq "config_sha256=${config_hash%% *}" "$contract"; then
        printf 'Kernel files do not match %s\n' "$contract" >&2
        exit 1
    fi
    read_capability() {
        local number
        number=$(sed -n "s/^$1=//p" "$contract")
        [[ $number =~ ^[01]$ ]] || return 1
        printf '%s\n' "$number"
    }
    UML_OHOS_DISK_KERNEL=$(read_capability disk)
    UML_OHOS_SYSTEM_KERNEL=$(read_capability system)
    UML_OHOS_NETWORK_KERNEL=$(read_capability network)
    UML_OHOS_SMP_KERNEL=$(read_capability smp)
    UML_OHOS_HOSTFS_IMPORTS=$(read_capability hostfs)
    UML_OHOS_X86_GUEST=0
    guest=$(sed -n 's/^guest_slice=//p' "$contract")
    abi_version=$(sed -n 's/^bridge_abi_version=//p' "$contract")
    abi_fingerprint=$(sed -n 's/^bridge_abi_fingerprint=//p' "$contract")
    if [[ ! $abi_version =~ ^[0-9]+$ || ! $abi_fingerprint =~ ^0x[0-9a-f]{16}$ ]]; then
        printf 'Invalid UML bridge identity in %s\n' "$contract" >&2
        exit 1
    fi
    case $guest in
        arm64) ;;
        x86_64) UML_OHOS_X86_GUEST=1 ;;
        *) printf 'Invalid guest slice in %s\n' "$contract" >&2; exit 1 ;;
    esac
    if [[ -n $expected_guest && $guest != "$expected_guest" ]]; then
        printf 'Kernel guest slice mismatch: %s requires %s, found %s\n' "$1" "$expected_guest" "$guest" >&2
        exit 1
    fi
    export UML_OHOS_DISK_KERNEL UML_OHOS_SYSTEM_KERNEL UML_OHOS_NETWORK_KERNEL UML_OHOS_SMP_KERNEL
    export UML_OHOS_HOSTFS_IMPORTS UML_OHOS_X86_GUEST
fi
check=$(UML_OHOS_PRINT_IMPORT_CONTRACT=1 bash "$here/check-shell-imports.sh" "$1")
printf '%s\n' "$check"
expected=$(sed -n 's/^UML_KERNEL_IMPORTS_SHA256=//p' <<<"$check")
if [[ -f $contract ]] && ! grep -Fxq "imports_sha256=$expected" "$contract"; then
    printf 'Kernel imports do not match %s\n' "$contract" >&2
    exit 1
fi
worker_strings=$("${READELF:-readelf}" -Wp .rodata "$2")
if [[ -f $contract ]]; then
    bridge=$(sed -En 's/^ *\[[[:space:]]*[0-9a-fA-F]+\] +UML_BRIDGE_ABI=([0-9]+U:0x[0-9a-f]+ULL)$/\1/p' \
        <<<"$worker_strings")
    if [[ $bridge != "${abi_version}U:${abi_fingerprint}ULL" ]]; then
        printf 'Mismatched UML bridge ABI for %s and %s\n' "$1" "$2" >&2
        exit 1
    fi
fi
actual=$(sed -En 's/^ *\[[[:space:]]*[0-9a-fA-F]+\] +UML_KERNEL_IMPORTS_SHA256=([a-f0-9]{64})$/\1/p' \
    <<<"$worker_strings")
if [[ ! $expected =~ ^[a-f0-9]{64}$ || $expected != "$actual" ]]; then
    printf 'Mismatched UML kernel and worker contracts\n  kernel %s: %s\n  worker %s: %s\n' \
        "$1" "${expected:-missing}" "$2" "${actual:-missing}" >&2
    exit 1
fi
if [[ -n $renderer ]]; then
    actual_renderer=$(sed -En 's/^ *\[[[:space:]]*[0-9a-fA-F]+\] +UML_WORKER_RENDERER=([a-z0-9]+)$/\1/p' <<<"$worker_strings")
    if [[ $actual_renderer != "$renderer" ]]; then
        printf 'Worker renderer mismatch: %s requires %s, found %s\n' "$2" "$renderer" "${actual_renderer:-unmarked}" >&2
        exit 1
    fi
fi
if (( native_buffer )); then
    grep -Eq '^ *\[[[:space:]]*[0-9a-fA-F]+\] +UML_WORKER_NATIVE_BUFFER_IMAGE=1$' <<<"$worker_strings" ||
        { printf 'Worker lacks the NativeBuffer image capability: %s\n' "$2" >&2; exit 1; }
fi
if [[ -n $input ]]; then
    actual_input=$(sed -En 's/^ *\[[[:space:]]*[0-9a-fA-F]+\] +UML_WORKER_INPUT=([a-z-]+)$/\1/p' <<<"$worker_strings")
    if [[ $actual_input != "$input" ]]; then
        printf 'Worker input mismatch: %s requires %s, found %s\n' "$2" "$input" "${actual_input:-unmarked}" >&2
        exit 1
    fi
fi
