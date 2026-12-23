#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 3 || $# > 4 )) || [[ $# == 4 && $4 != x86-smp && $4 != x86-tso ]]; then
    printf 'usage: %s KERNARIUM_CHECKOUT OHOS_NDK NEW_OUTPUT_DIR [x86-smp|x86-tso]\n' "$0" >&2
    exit 2
fi

dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
revision=$(cat "$dir/../../../kernel/mainline-6.18/kernarium.rev")
llvm=$(realpath -- "$2")/llvm/bin
arm_clang=${KERNARIUM_ARM_CLANG:-clang}
mkdir -- "$3"
out=$(realpath -- "$3")
mkdir -- "$out/sources" "$out/arm" "$out/x86"
paths=(
    tests/integration/aarch32/aarch32_probe.S
    tests/integration/aarch32/make_elf32.py
    tests/integration/aarch32/aarch32_guest_probe.py
    tests/integration/aarch32/aarch64_dirty.s
    tests/integration/x86_64/exception_probe.cpp
    tests/integration/x86_64/probe_runner.py
    tests/integration/x86_64/run_guest_x86_64_exceptions.py
    tests/integration/support/guest.py
)
x86_suites=(exceptions)
if [[ ${4:-} == x86-smp ]]; then
    x86_suites+=(code_change fork_cow fork_flush page_cache_flush)
    paths+=(
        tests/integration/x86_64/code_change_probe.cpp
        tests/integration/x86_64/fork_cow_probe.cpp
        tests/integration/x86_64/page_cache_flush_probe.cpp
        tests/integration/x86_64/run_guest_x86_64_code_change.py
        tests/integration/x86_64/run_guest_x86_64_fork_cow.py
        tests/integration/x86_64/run_guest_x86_64_fork_flush.py
        tests/integration/x86_64/run_guest_x86_64_page_cache_flush.py
        tests/integration/smp/guest_fork_flush.cpp
    )
elif [[ ${4:-} == x86-tso ]]; then
    x86_suites+=(tso_litmus)
    paths+=(
        tests/integration/x86_64/tso_litmus_probe.cpp
        tests/integration/x86_64/mm_shared_log.py
        tests/integration/x86_64/run_guest_x86_64_tso_litmus.py
    )
fi
git -C "$1" archive "$revision" -- "${paths[@]}" | tar -x -C "$out/sources"
printf '%s\n' "$revision" > "$out/kernarium.rev"
(cd "$out/sources" && sha256sum -- "${paths[@]}") > "$out/sources.sha256"
tests="$out/sources/tests/integration"
"$arm_clang" --version > "$out/arm-compiler.txt"
"$llvm/clang++" --version > "$out/x86-compiler.txt"
# The OHOS NDK's Clang 15 can leave ARM instructions misaligned after .thumb.
# Host Clang 17 produces the object consumed by the original ELF32 wrapper.
"$arm_clang" --target=armv7-unknown-linux-gnueabihf -mfpu=neon-vfpv4 -mfloat-abi=hard \
    -c "$tests/aarch32/aarch32_probe.S" -o "$out/aarch32_probe.o"
for layout in 64k 4k; do
    python3 -IB "$tests/aarch32/make_elf32.py" --layout "$layout" \
        "$out/aarch32_probe.o" "$out/arm/arm-$layout"
    chmod 755 "$out/arm/arm-$layout"
done
install -m 644 "$tests/aarch32/"{aarch32_guest_probe.py,aarch64_dirty.s} "$out/arm/"

python3 -IB - "$tests" "$llvm/clang++" "$out/x86" "${x86_suites[@]}" <<'PY'
import sys
from importlib import import_module
from pathlib import Path

tests, compiler, output = map(Path, sys.argv[1:4])
sys.path[:0] = [str(tests / name) for name in ("x86_64", "support")]
from probe_runner import build_probes

for suite in sys.argv[4:]:
    runner = import_module(f"run_guest_x86_64_{suite}")
    for path, payload in build_probes(str(compiler), runner.PROBE, runner.PROBES).items():
        output_file = output / Path(path).name
        output_file.write_bytes(payload.contents)
        output_file.chmod(payload.mode)
PY

for abi in arm x86; do
    install -m 755 "$dir/run-kernarium-abi" "$out/$abi/run-kernarium-abi"
done
(cd "$out" && sha256sum arm/* x86/*) > "$out/payloads.sha256"
