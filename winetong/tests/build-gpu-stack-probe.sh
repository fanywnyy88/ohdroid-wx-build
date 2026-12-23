#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the WineTong graphics-stack probe for both Windows bitnesses.
#
# Usage:
#   WINETONG_PE64_CC=x86_64-w64-mingw32-clang \
#   WINETONG_PE32_CC=i686-w64-mingw32-clang \
#     bash winetong/tests/build-gpu-stack-probe.sh OUTPUT_DIR
#
# OUTPUT_DIR receives gpu-stack-probe-x86_64.exe, gpu-stack-probe-i686.exe
# and gpu-stack-dxvk.exe (the optional prefix helper). When
# WINETONG_VULKAN_INCLUDE names a directory containing vulkan/vulkan.h, the
# script also builds gpu-vulkan-probe-x86_64.exe, which tests vkCreateDevice
# without DXVK. The compilers default to the names on PATH; no toolchain path
# is stored in this repository. Run winetong/tests/gpu-stack-report.py after
# the probe has run to turn the JSONL into a table.
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
out=$(realpath -m -- "$1")
cc64=${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}
cc32=${WINETONG_PE32_CC:-i686-w64-mingw32-clang}
source_file="$tests/gpu-stack-probe.c"
flags=(-std=c11 -O2 -Wall -Wextra -Werror)
libs=(-ld3dcompiler -ldxguid -lversion -luser32 -lgdi32)

printf '[gpu-stack-probe] source %s\n' "$source_file"
test -r "$source_file"
for compiler in "$cc64" "$cc32"; do
    if ! command -v "$compiler" >/dev/null 2>&1; then
        printf '[gpu-stack-probe] compiler not found: %s\n' "$compiler" >&2
        printf '[gpu-stack-probe] set WINETONG_PE64_CC/WINETONG_PE32_CC to a MinGW compiler\n' >&2
        exit 1
    fi
done

mkdir -p -- "$out"
printf '[gpu-stack-probe] output %s\n' "$out"

printf '[gpu-stack-probe] build x86_64\n'
"$cc64" "${flags[@]}" "$source_file" -o "$out/gpu-stack-probe-x86_64.exe" "${libs[@]}"
file -b -- "$out/gpu-stack-probe-x86_64.exe" | grep -Eq '^PE32\+.*x86-64' || {
    printf '[gpu-stack-probe] not a PE32+ x86-64 image: %s\n' "$out/gpu-stack-probe-x86_64.exe" >&2
    exit 1
}

printf '[gpu-stack-probe] build i686\n'
"$cc32" "${flags[@]}" "$source_file" -o "$out/gpu-stack-probe-i686.exe" "${libs[@]}"
file -b -- "$out/gpu-stack-probe-i686.exe" | grep -Eq '^PE32 .*Intel 80386' || {
    printf '[gpu-stack-probe] not a PE32 i386 image: %s\n' "$out/gpu-stack-probe-i686.exe" >&2
    exit 1
}

printf '[gpu-stack-probe] build DXVK prefix helper x86_64\n'
"$cc64" "${flags[@]}" "$tests/gpu-stack-dxvk.c" -o "$out/gpu-stack-dxvk.exe" -ladvapi32
file -b -- "$out/gpu-stack-dxvk.exe" | grep -Eq '^PE32\+.*x86-64' || {
    printf '[gpu-stack-probe] not a PE32+ x86-64 image: %s\n' "$out/gpu-stack-dxvk.exe" >&2
    exit 1
}

if [[ -n ${WINETONG_VULKAN_INCLUDE:-} ]]; then
    printf '[gpu-stack-probe] build Vulkan device probe x86_64\n'
    "$cc64" "${flags[@]}" -idirafter "$WINETONG_VULKAN_INCLUDE" \
        "$tests/gpu-vulkan-probe.c" -o "$out/gpu-vulkan-probe-x86_64.exe"
    file -b -- "$out/gpu-vulkan-probe-x86_64.exe" | grep -Eq '^PE32\+.*x86-64' || {
        printf '[gpu-stack-probe] not a PE32+ x86-64 image: %s\n' \
            "$out/gpu-vulkan-probe-x86_64.exe" >&2
        exit 1
    }
else
    printf '[gpu-stack-probe] skipping Vulkan device probe (WINETONG_VULKAN_INCLUDE unset)\n'
fi

printf '[gpu-stack-probe] done\n'
