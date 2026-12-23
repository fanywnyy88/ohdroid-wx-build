#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build only the selected upstream test programs on AArch64 Linux.
set -euo pipefail
if (( $# != 3 )); then
    printf 'usage: %s LTP_ARCHIVE PREPARED_LTP_PLAN NEW_BUILD_DIR\n' "$0" >&2
    exit 2
fi
dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
archive=$(realpath -- "$1")
plan=$(realpath -- "$2")
mkdir -- "$3"
out=$(realpath -- "$3")
expected=$(awk '{print $1}' "$dir/ltp.sha256")
printf '%s  %s\n' "$expected" "$archive" | sha256sum -c -
mkdir "$out/source" "$out/guest"
tar -xJf "$archive" --strip-components=1 -C "$out/source"
(
    cd "$out/source"
    ./configure LDFLAGS=-static
    make -C lib -j"${UML_BUILD_JOBS:-4}"
)
bin="$out/guest/testcases/bin"
mkdir -p "$bin"
while IFS=$'\t' read -r name _; do
    [[ $name =~ ^[[:alnum:]_]+$ ]] || exit 1
    mapfile -t found < <(find "$out/source/testcases/kernel/syscalls" -name "$name.c" -type f)
    if (( ${#found[@]} != 1 )); then
        printf 'No unique upstream source for %s\n' "$name" >&2
        exit 1
    fi
    source=$(dirname -- "${found[0]}")
    make -C "$source" "$name"
    readelf -h "$source/$name" | grep -q 'Machine:.*AArch64'
    if readelf -Wl "$source/$name" | grep -q INTERP; then
        printf 'Expected a static test program for %s\n' "$name" >&2
        exit 1
    fi
    install -m 755 "$source/$name" "$bin/$name"
done < "$plan/cases.tsv"
install -m 644 "$plan/cases.tsv" "$out/guest/cases.tsv"
install -m 755 "$plan/run-ltp" "$out/guest/run-ltp"
if [[ -f $plan/kernel.config ]]; then
    install -m 644 "$plan/kernel.config" "$out/guest/kernel.config"
fi
printf 'LTP_COMPAT_BUILT=%s\n' "$(wc -l < "$plan/cases.tsv")"
