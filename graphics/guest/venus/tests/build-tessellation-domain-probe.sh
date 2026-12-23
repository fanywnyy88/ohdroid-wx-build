#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s MESA_SOURCE OUTPUT_DIRECTORY AMD64_SYSROOT_OR_native\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
mesa=$(realpath -e -- "$1")
out=$(realpath -m -- "$2")
mkdir -p -- "$out"
reference_dir="$mesa/src/gallium/auxiliary/tessellator"
"${CXX:-c++}" -std=c++17 -O2 -I"$mesa/include" -I"$mesa/src" -I"$reference_dir" \
    "$tests/tessellation-domain-reference.cpp" "$reference_dir/tessellator.cpp" -o "$out/reference"
"$out/reference" > "$out/tessellation-domain-reference.bin"
bash "$tests/../build-tessellation-domain.sh" "$mesa" "$out/tessellation-domain.spv"
flags=(-std=c11 -O2 -Wall -Wextra -Werror)
if [[ $3 == native ]]; then
    "${CC:-cc}" "${flags[@]}" "$tests/venus-tessellation-domain.c" -Wl,-l:libvulkan.so.1 \
        -o "$out/venus-tessellation-domain"
else
    sysroot=$(realpath -e -- "$3")
    lib="$sysroot/usr/lib/x86_64-linux-gnu"
    "${UML_VENUS_CC:-clang}" --target=x86_64-linux-gnu --sysroot="$sysroot" -fuse-ld=lld \
        "${flags[@]}" -nostdlib -no-pie -Wl,--dynamic-linker,/lib64/ld-linux-x86-64.so.2 -Wl,-z,max-page-size=4096 \
        "$lib/crt1.o" "$lib/crti.o" -L"$lib" "$tests/venus-tessellation-domain.c" \
        -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-tessellation-domain"
fi
