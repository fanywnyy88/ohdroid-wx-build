#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 3 || $# > 4 )) || [[ $# == 4 && $4 != user-memory && $4 != storage && $4 != vsock && $4 != hvc-input && $4 != linux-config && $4 != linux-hardening ]]; then
    printf 'usage: %s KERNARIUM_CHECKOUT AARCH64_LINUX_GXX NEW_OUTPUT_DIR [user-memory|storage|vsock|hvc-input|linux-config|linux-hardening]\n' "$0" >&2
    exit 2
fi

dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
revision=$(cat "$dir/../../../kernel/mainline-6.18/kernarium.rev")
compiler=$(command -v -- "$2")
if [[ ${4:-} == linux-config ]]; then
    if ! command -v mkfs.xfs mkfs.btrfs >/dev/null; then
        printf 'linux-config requires mkfs.xfs and mkfs.btrfs on the build host\n' >&2
        exit 2
    fi
fi
mkdir -- "$3"
out=$(realpath -- "$3")
mkdir -- "$out/sources" "$out/guest"
source_dir=tests/integration/kernel
paths=()
if [[ ${4:-} == vsock || ${4:-} == hvc-input ]]; then
    python_probes=()
    cpp_probes=()
    if [[ $4 == vsock ]]; then
        paths+=(tests/integration/vsock/run_guest_vsock_stream.py)
        payload_name=vsock_server.py
        source_variable=GUEST_SERVER
    else
        paths+=(tests/integration/console/run_guest_console_concurrent_input.py)
        payload_name=reader.py
        source_variable=READER
    fi
elif [[ ${4:-} == user-memory ]]; then
    python_probes=(user_strings)
    cpp_probes=(stack_pointer)
elif [[ ${4:-} == storage ]]; then
    python_probes=(ubd_request_memory ext4_prealloc_reclaim)
    cpp_probes=()
elif [[ ${4:-} == linux-config ]]; then
    python_probes=()
    cpp_probes=()
    paths+=("$source_dir/kernel_config_probe.cpp")
    config_probe=kernel-config-linux
elif [[ ${4:-} == linux-hardening ]]; then
    python_probes=(user_strings signal_restart)
    cpp_probes=(stack_pointer signal_unwind)
    paths+=("$source_dir/kernel_config_probe.cpp")
    config_probe=kernel-config-hardening
else
    python_probes=(ptrace_pstate signal_restart native_window_unmap)
    cpp_probes=(ptrace_syscall_args tagged_addr signal_unwind vdso vdso_libc)
fi
for probe in "${python_probes[@]}"; do paths+=("$source_dir/${probe}_probe.py"); done
for probe in "${cpp_probes[@]}"; do paths+=("$source_dir/${probe}_probe.cpp"); done
git -C "$1" archive "$revision" -- "${paths[@]}" | tar -x -C "$out/sources"
printf '%s\n' "$revision" > "$out/kernarium.rev"
(cd "$out/sources" && sha256sum -- "${paths[@]}") > "$out/sources.sha256"
"$compiler" --version > "$out/compiler.txt"

if [[ -n ${payload_name:-} ]]; then
    python3 - "$out/sources/${paths[0]}" "$out/guest/$payload_name" "$source_variable" <<'PY'
import ast
import pathlib
import sys

source, destination = map(pathlib.Path, sys.argv[1:3])
name = sys.argv[3]
values = {}
for node in ast.parse(source.read_text()).body:
    if not isinstance(node, ast.Assign) or len(node.targets) != 1 or not isinstance(node.targets[0], ast.Name):
        continue
    variable = node.targets[0].id
    if variable == "PAD":
        values["PAD"] = ast.literal_eval(node.value)
    if variable == name:
        # The pinned console reader is an f-string that substitutes PAD.
        payload = eval(compile(ast.Expression(node.value), str(source), "eval"), {"__builtins__": {}}, values)
        destination.write_text(payload)
        break
else:
    sys.exit(f"upstream {name} is absent")
PY
fi

for probe in "${python_probes[@]}"; do
    install -m 644 "$out/sources/$source_dir/${probe}_probe.py" "$out/guest/"
done
# Match the compiler flags in tests/integration/CMakeLists.txt and run_guest_probe.py.
# Dynamically linked probes resolve against the Ubuntu guest's glibc.
for probe in "${cpp_probes[@]}"; do
    flags=(-Wall -Wextra -Werror)
    case "$probe" in
        tagged_addr) flags+=(-pthread) ;;
        signal_unwind) flags=(-g -fno-omit-frame-pointer -rdynamic -pthread) ;;
        vdso) flags+=(-ffreestanding -nostdlib -static -no-pie -fno-stack-protector -fno-exceptions -fno-rtti) ;;
        vdso_libc) flags+=(-fno-exceptions -fno-rtti) ;;
        stack_pointer) flags=() ;;
    esac
    binary="$out/guest/$probe"
    "$compiler" -std=c++20 -O2 "${flags[@]}" "$out/sources/$source_dir/${probe}_probe.cpp" -o "$binary"
    readelf -Wh "$binary" | grep -E 'Machine:[[:space:]]+AArch64' >/dev/null
    readelf -Wld "$binary" > "$out/$probe.elf.txt"
    if [[ $probe == vdso ]]; then
        if grep -Eq 'INTERP|NEEDED' "$out/$probe.elf.txt"; then exit 1; fi
    else
        grep -Fq 'Requesting program interpreter: /lib/ld-linux-aarch64.so.1' "$out/$probe.elf.txt"
    fi
done
if [[ -n ${config_probe:-} ]]; then
    # Compile the unchanged upstream functions with our diagnostic entry.
    probe="$out/guest/$config_probe"
    "$compiler" -std=c++20 -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
        -Wl,--gc-sections -s -I"$out/sources/$source_dir" "$dir/$config_probe.cpp" -o "$probe"
    readelf -Whld "$probe" >"$out/$config_probe.elf.txt"
    grep -Eq 'Machine:[[:space:]]+AArch64' "$out/$config_probe.elf.txt"
    grep -Fq 'Requesting program interpreter: /lib/ld-linux-aarch64.so.1' "$out/$config_probe.elf.txt"
fi
if [[ ${4:-} == linux-config ]]; then
    truncate -s 512M "$out/xfs-format.img"
    mkfs.xfs -q -f "$out/xfs-format.img"
    # mkfs writes zeroes across the log. Keep those blocks sparse for /run.
    cp --sparse=always "$out/xfs-format.img" "$out/guest/xfs.img"
    unlink "$out/xfs-format.img"
    truncate -s 128M "$out/guest/btrfs.img"
    mkfs.btrfs -q -f "$out/guest/btrfs.img"
    {
        mkfs.xfs -V
        mkfs.btrfs --version
    } >"$out/mkfs-versions.txt"
fi
install -m 755 "$dir/run-kernarium-abi" "$out/guest/"
(cd "$out" && sha256sum guest/*) > "$out/payloads.sha256"
