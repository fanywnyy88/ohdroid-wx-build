#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s AMD64_SYSROOT VIRGL_HEADERS_DIR OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
venus=$(dirname -- "$tests")
sources="$venus/../../../tools/rootfs"
sysroot=$(realpath -e -- "$1")
headers=$(realpath -e -- "$2")
out=$(realpath -m -- "$3")
cc=${UML_VENUS_CC:-clang}
lib="$sysroot/usr/lib/x86_64-linux-gnu"
mkdir -p -- "$out"

args=(--target=x86_64-linux-gnu --sysroot="$sysroot" -fuse-ld=lld
    -std=c11 -O2 -Wall -Wextra -Werror -isystem "$sysroot/usr/include/libdrm"
    -nostdlib -no-pie -Wl,--dynamic-linker,/lib64/ld-linux-x86-64.so.2
    -Wl,-z,max-page-size=4096 "$lib/crt1.o" "$lib/crti.o" -L"$lib")
scanout="$sources/gpu-probe/kms_scanout.c"

"$cc" "${args[@]}" -I"$headers" "$sources/virgl-probe/guest.c" "$scanout" \
    -Wl,-l:libgbm.so.1,-l:libEGL.so.1,-l:libGLESv2.so.2,-l:libdrm.so.2 \
    -lc "$lib/crtn.o" -o "$out/virgl-guest"
"$cc" "${args[@]}" "$sources/venus-probe/guest.c" "$scanout" \
    -Wl,-l:libvulkan.so.1,-l:libdrm.so.2 -lc "$lib/crtn.o" -o "$out/venus-guest"
"$cc" "${args[@]}" "$sources/venus-probe/device-features.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-features"
"$cc" "${args[@]}" "$tests/venus-load-none.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-load-none"
"$cc" "${args[@]}" "$tests/venus-compute-statistics.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-compute-statistics"
"$cc" "${args[@]}" "$tests/venus-ia-statistics.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-ia-statistics"
stream_sources=()
int64_sources=()
viewport_sources=()
vertex_replay_sources=()
if [[ ${UML_VENUS_MESA_SOURCE:-} ]]; then
    python3 - "$UML_VENUS_MESA_SOURCE/src/vulkan/registry/vk.xml" "$out/disjoint-formats.inc" <<'PYTHON'
from pathlib import Path
from xml.etree import ElementTree
import sys

registry, output = map(Path, sys.argv[1:])
formats = ElementTree.parse(registry).findall("./formats/format")
with output.open("w") as generated:
    for entry in formats:
        name = entry.attrib["name"]
        if name != "VK_FORMAT_UNDEFINED":
            generated.write(f'    {{ {name}, "{name}" }},\n')
PYTHON
    "$cc" "${args[@]}" -I"$UML_VENUS_MESA_SOURCE/include" -I"$out" \
        "$tests/venus-disjoint-formats.c" -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-disjoint-formats"
    stream_sources=(-DWINETONG_VENUS_LOWER -I"$UML_VENUS_MESA_SOURCE/src" "$venus/vn_xfb_streams.c")
    int64_sources=(-DWINETONG_VENUS_LOWER -I"$UML_VENUS_MESA_SOURCE/src"
        "$venus/vn_int64.c" "$venus/vn_tess_isoline.c" "$venus/vn_geometry_clip.c" "$venus/vn_viewport_lower.c")
    viewport_sources=(-DWINETONG_VENUS_VIEWPORT -I"$UML_VENUS_MESA_SOURCE/src" -I"$venus"
        "$venus/vn_viewport.c" "$venus/vn_viewport_lower.c")
    vertex_replay_sources=(-DWINETONG_VENUS_VERTEX_REPLAY -I"$UML_VENUS_MESA_SOURCE/src"
        "$venus/vn_vertex_replay.c" "$venus/vn_xfb_position.c")
fi
"$cc" "${args[@]}" "${stream_sources[@]}" "$tests/venus-stream-shaders.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-stream-shaders"
"$cc" "${args[@]}" "$tests/venus-blend-attachments.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-blend-attachments"
"$cc" "${args[@]}" "$tests/venus-blend-writeback.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-blend-writeback"
"$cc" "${args[@]}" "$tests/venus-bcn-contract.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-bcn-contract"
"$cc" "${args[@]}" "$tests/venus-bcn-transfer.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-bcn-transfer"
"$cc" "${args[@]}" "$tests/venus-rgba4-volume.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-rgba4-volume"
"$cc" "${args[@]}" "$tests/venus-rgba4-sample.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-rgba4-sample"
"$cc" "${args[@]}" "$tests/venus-queues.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-queues"
"$cc" "${args[@]}" "${viewport_sources[@]}" "$tests/venus-viewport-remap.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-viewport-remap"
"$cc" "${args[@]}" "${int64_sources[@]}" "$tests/venus-int64.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-int64"
"$cc" "${args[@]}" "$tests/venus-int64-varyings.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-int64-varyings"
"$cc" "${args[@]}" "$tests/venus-tessellation.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-tessellation"
"$cc" "${args[@]}" "$tests/venus-tile-logic.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-tile-logic"
"$cc" "${args[@]}" -I"$venus" "${vertex_replay_sources[@]}" "$tests/venus-vertex-uav.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-vertex-uav"
