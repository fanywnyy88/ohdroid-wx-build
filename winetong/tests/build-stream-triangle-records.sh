#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s AMD64_SYSROOT DXVK_TRIANGLE_SHADER_DIRECTORY OUTPUT_DIRECTORY\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
venus_tests="$tests/../../graphics/guest/venus/tests"
sysroot=$(realpath -e -- "$1")
triangle=$(realpath -e -- "$2")
out=$(realpath -m -- "$3")
lib="$sysroot/usr/lib/x86_64-linux-gnu"
mkdir -p -- "$out"
shader="$venus_tests/venus-stream-triangle-records.glsl"
"${GLSLC:-glslc}" --target-env=vulkan1.3 -O -fshader-stage=vertex -DSTREAM_RECORD_VERTEX "$shader" -o "$out/records.vert.spv"
for layout in separate packed; do
    options=()
    if [[ $layout == packed ]]; then options=(-DSTREAM_RECORD_PACKED); fi
    native="$out/$layout-native.geom.spv"
    "${GLSLC:-glslc}" --target-env=vulkan1.3 -O -fshader-stage=geometry "${options[@]}" "$shader" -o "$native"
    # The replay uses the same varying internally. Feed the application
    # pipeline the original BuiltIn Position to exercise the driver link.
    assembly=$(spirv-dis "$native")
    test "$(grep -Ec 'OpDecorate .* Location 3$' <<< "$assembly")" = 1
    sed -E 's/(OpDecorate .* )Location 3$/\1BuiltIn Position/' <<< "$assembly" |
        spirv-as --target-env vulkan1.3 - -o "$out/$layout-tess.geom.spv"
done
for stage in vert tesc tese; do
    install -m 0644 "$triangle/dxvk.$stage.spv" "$out/"
done
for module in "$out"/*.spv; do
    spirv-val --target-env vulkan1.3 "$module"
done

linker=(-fuse-ld=lld)
if [[ -n ${WINETONG_LLD:-} ]]; then linker=(--ld-path="$WINETONG_LLD"); fi
"${WINETONG_AMD64_CLANG:-clang}" --target=x86_64-linux-gnu --sysroot="$sysroot" "${linker[@]}" \
    -std=c11 -O2 -Wall -Wextra -Werror -pthread -nostdlib -no-pie -Wl,--dynamic-linker,/lib64/ld-linux-x86-64.so.2 \
    -Wl,-z,max-page-size=4096 "$lib/crt1.o" "$lib/crti.o" -L"$lib" "$venus_tests/venus-isoline-execution.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/records"
