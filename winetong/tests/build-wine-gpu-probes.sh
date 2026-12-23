#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

arch=i386:x86-64
cc=${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}
dll_flags=()
if [[ ${1:-} == --pe32 ]]; then
    arch=i386
    cc=${WINETONG_PE32_CC:-i686-w64-mingw32-clang}
    dll_flags=(-k)
    shift
fi
if (( $# != 2 )); then
    printf 'usage: %s [--pe32] VULKAN_HEADERS_ROOT OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
nm=${WINETONG_PE_NM:-llvm-nm}
dlltool=${WINETONG_PE_DLLTOOL:-llvm-dlltool}
headers=$(realpath -e -- "$1")
out=$(realpath -m -- "$2")
mkdir -p -- "$out"
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT

flags=(-std=c11 -O2 -Wall -Wextra -Werror)
"$cc" "${flags[@]}" "$tests/wgl-probe.c" -o "$out/gpu-wgl.exe" -lopengl32 -lgdi32 -luser32
"$cc" "${flags[@]}" -idirafter "$headers" -DUML_VENUS_WIN32 \
    -c "$tests/../../tools/rootfs/venus-probe/headless.c" -o "$scratch/venus-win32.o"
{
    printf 'LIBRARY vulkan-1.dll\nEXPORTS\n'
    "$nm" --undefined-only "$scratch/venus-win32.o" |
        awk '$NF ~ /^(__imp_)?_?vk[A-Z]/ { sub(/^__imp_/, "", $NF); sub(/^_/, "", $NF); print $NF }' |
        LC_ALL=C sort -u
} > "$scratch/vulkan-1.def"
"$dlltool" -m "$arch" "${dll_flags[@]}" -d "$scratch/vulkan-1.def" -l "$scratch/libvulkan-1.a"
"$cc" "$scratch/venus-win32.o" "$scratch/libvulkan-1.a" -o "$out/gpu-vulkan.exe" -luser32
