#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 3 || $# > 4 )) || [[ $# == 4 && $4 != shared-memory && $4 != futex-vmas ]]; then
    printf 'usage: %s KERNARIUM_CHECKOUT OHOS_NDK NEW_OUTPUT_DIR [shared-memory|futex-vmas]\n' "$0" >&2
    exit 2
fi

dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
revision=$(cat "$dir/../../../kernel/mainline-6.18/kernarium.rev")
compiler=$(realpath -- "$2")/llvm/bin/clang++
mkdir -- "$3"
out=$(realpath -- "$3")
mkdir -- "$out/sources" "$out/smp"
source_dir=tests/integration/smp
if [[ ${4:-} == shared-memory ]]; then
    paths=(tests/integration/bpf/bpf_callbacks_probe.py
        tests/integration/kernel/shared_memory_probe.cpp
        tests/integration/kernel/run_guest_shared_memory.py)
elif [[ ${4:-} == futex-vmas ]]; then
    paths=(tests/integration/futex/futex_atomic_probe.cpp "$source_dir/guest_exit_shared_vmas.cpp")
else
    paths=("$source_dir/guest_ipi_wakeup.py" "$source_dir/guest_code_change.cpp"
        "$source_dir/guest_fork_flush.cpp" "$source_dir/guest_fork_cow_coherence.cpp"
        "$source_dir/guest_shared_mmap_stress.S")
fi
git -C "$1" archive "$revision" -- "${paths[@]}" | tar -x -C "$out/sources"
printf '%s\n' "$revision" > "$out/kernarium.rev"
(cd "$out/sources" && sha256sum -- "${paths[@]}") > "$out/sources.sha256"
"$compiler" --version > "$out/compiler.txt"

link_flags=(-nostdlib -static -fuse-ld=lld -Wl,-e,_start)
# Use the flags from the pinned integration CMake targets for the static ELF probes.
compile_probe() {
    local source=$1 name=$2
    shift 2
    "$compiler" --target=aarch64-unknown-linux-gnu -std=c++20 -O2 -Wall -Wextra -Werror \
        "$@" -ffreestanding -fno-exceptions -fno-rtti \
        -fno-stack-protector -fno-asynchronous-unwind-tables "${link_flags[@]}" -Wl,-s \
        "$out/sources/$source" -o "$out/smp/$name"
}
if [[ ${4:-} == shared-memory ]]; then
    install -m 644 "$out/sources/${paths[0]}" "$out/smp/"
    compile_probe "${paths[1]}" shared_memory_probe -march=armv8.1-a -mno-outline-atomics
    python3 - "$out/sources/${paths[2]}" > "$out/smp/shared-memory.expected" <<'PY'
import ast
from pathlib import Path
import sys

tree = ast.parse(Path(sys.argv[1]).read_text(encoding="utf-8"))
for node in tree.body:
    if isinstance(node, ast.Assign) and any(
        isinstance(target, ast.Name) and target.id == "EXPECTED_RESULTS"
        for target in node.targets
    ):
        print(*sorted(ast.literal_eval(node.value)), sep="\n")
        break
else:
    raise SystemExit("missing Kernarium shared-memory verdict list")
PY
elif [[ ${4:-} == futex-vmas ]]; then
    compile_probe "${paths[1]}" exit_shared_vmas -march=armv8-a
    guest_compiler=$(command -v -- "${UML_AARCH64_LINUX_GXX:-g++}")
    guest_flags=(-std=c++20 -O2 -pthread -static -s)
    if [[ -n ${UML_AARCH64_LIBSTDCXX_DIR:-} ]]; then
        guest_flags+=(-B "$(realpath -- "$UML_AARCH64_LIBSTDCXX_DIR")/")
    fi
    "$guest_compiler" --version >> "$out/compiler.txt"
    archive=$("$guest_compiler" "${guest_flags[@]}" -print-file-name=libstdc++.a)
    if [[ ! -f $archive ]]; then
        printf 'AArch64 static libstdc++ is required. Set UML_AARCH64_LIBSTDCXX_DIR to its directory.\n' >&2
        exit 2
    fi
    sha256sum -- "$archive" > "$out/static-libstdcxx.sha256"
    "$guest_compiler" "${guest_flags[@]}" "$out/sources/${paths[0]}" -o "$out/smp/futex_atomic"
    for probe in futex_atomic exit_shared_vmas; do
        readelf -Whld "$out/smp/$probe" > "$out/$probe.elf.txt"
        grep -E 'Machine:[[:space:]]+AArch64' "$out/$probe.elf.txt" >/dev/null
        if grep -Eq 'INTERP|NEEDED' "$out/$probe.elf.txt"; then exit 1; fi
    done
else
    for probe in code_change fork_flush fork_cow_coherence; do
        compile_probe "$source_dir/guest_$probe.cpp" "$probe" -march=armv8.1-a -mno-outline-atomics
    done
    "$compiler" --target=aarch64-unknown-linux-gnu "${link_flags[@]}" \
        "$out/sources/$source_dir/guest_shared_mmap_stress.S" -o "$out/smp/shared_mmap_stress"
    install -m 644 "$out/sources/$source_dir/guest_ipi_wakeup.py" "$out/smp/"
    install -m 644 "$dir/check-cpu-hotplug.py" "$out/smp/"
fi
install -m 755 "$dir/run-kernarium-abi" "$out/smp/"
(cd "$out" && sha256sum smp/*) > "$out/payloads.sha256"
