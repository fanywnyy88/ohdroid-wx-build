#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT AARCH64_LINUX_GXX NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
revision=$(cat "$dir/../../../kernel/mainline-6.18/kernarium.rev")
compiler=$(command -v -- "$2")
mkdir -- "$3"
out=$(realpath -- "$3")
mkdir -- "$out/sources" "$out/lib"
source_dir=tests/integration/kernel
probes=(tlb_runs uaccess_fork_cow uaccess_fork_isolation uaccess_userfaultfd write_only_mapping)
paths=()
for probe in "${probes[@]}"; do
    paths+=("$source_dir/${probe}_probe.cpp")
done
git -C "$1" archive "$revision" -- "${paths[@]}" | tar -x -C "$out/sources"
printf '%s\n' "$revision" > "$out/kernarium.rev"
(cd "$out/sources" && sha256sum -- "${paths[@]}") > "$out/sources.sha256"
"$compiler" --version > "$out/compiler.txt"
adapted="$out/uaccess_userfaultfd_probe.cpp"
cp -- "$out/sources/$source_dir/uaccess_userfaultfd_probe.cpp" "$adapted"
git -C "$out" apply --no-index -p4 "$dir/kernarium-userfaultfd-wake-after-count.patch"
sha256sum -- "$adapted" > "$out/adapted.sha256"

# Use the flags of the pinned run_guest_probe.py and the CMake test entries.
# Bundle the same compiler's AArch64 Linux libc and C++ runtime with the probes.
for probe in "${probes[@]}"; do
    flags=()
    if [[ $probe != write_only_mapping ]]; then flags+=(-pthread); fi
    source="$out/sources/$source_dir/${probe}_probe.cpp"
    if [[ $probe == uaccess_userfaultfd ]]; then source=$adapted; fi
    "$compiler" -std=c++20 -O2 -Wall -Wextra -Werror "${flags[@]}" \
        "$source" -o "$out/$probe"
    readelf -W -l "$out/$probe" | grep -F 'Requesting program interpreter: /lib/ld-linux-aarch64.so.1' >/dev/null
done
for lib in ld-linux-aarch64.so.1 libc.so.6 libgcc_s.so.1 libm.so.6 libstdc++.so.6; do
    install -m 755 -- "$("$compiler" -print-file-name="$lib")" "$out/lib/$lib"
done
for elf in "${probes[@]/#/$out/}" "$out"/lib/*; do
    readelf -Wh "$elf" | grep -E 'Machine:[[:space:]]+AArch64' >/dev/null
    dynamic=$(readelf -Wd "$elf")
    while IFS= read -r dependency; do
        if [[ ! -f $out/lib/$dependency ]]; then
            printf '%s requires %s, which is missing from the guest runtime\n' "$elf" "$dependency" >&2
            exit 1
        fi
    done < <(sed -n 's/.*(NEEDED).*\[\([^]]*\)\].*/\1/p' <<< "$dynamic")
done
(cd "$out" && sha256sum -- "${probes[@]}" lib/*) > "$out/payloads.sha256"
