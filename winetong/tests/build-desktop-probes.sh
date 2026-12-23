#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi
source_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
mkdir -- "$1"
for arch in x86_64 i686; do
    compiler="${arch}-w64-mingw32-gcc"
    if ! command -v "$compiler" >/dev/null; then
        compiler="${arch}-w64-mingw32-clang"
    fi
    exe="$1/desktop-probe-$arch.exe"
    "$compiler" -std=c11 -O2 -Wall -Wextra -Werror -municode -mwindows \
        "$source_dir/desktop-probe.c" -o "$exe" -luser32
    file "$exe"
done
