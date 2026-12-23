#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 3 || $# > 4 )); then
    printf 'usage: %s AMD64_SYSROOT DXVK_ISOLINE_SHADER_DIRECTORY OUTPUT_DIRECTORY [DXVK_RESOURCE_SHADER_DIRECTORY]\n' "$0" >&2
    exit 2
fi
tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
venus_tests="$tests/../../graphics/guest/venus/tests"
sysroot=$(realpath -e -- "$1")
shaders=$(realpath -e -- "$2")
out=$(realpath -m -- "$3")
lib="$sysroot/usr/lib/x86_64-linux-gnu"
mkdir -p -- "$out"

python3 "$tests/convert-dxvk-isoline-probe.py" "$shaders" "$out"
for stage in vert tesc tese frag; do
    spirv-val --target-env vulkan1.3 "$shaders/dxvk.$stage.spv"
    install -m 0644 "$shaders/dxvk.$stage.spv" "$out/"
done
if [[ -n ${4:-} ]]; then
    resource_shaders=$(realpath -e -- "$4")
    python3 "$tests/convert-dxvk-isoline-probe.py" --resources "$resource_shaders" "$out/resources"
    for stage in tesc tese; do
        spirv-val --target-env vulkan1.3 "$resource_shaders/dxvk.$stage.spv"
        install -m 0644 "$resource_shaders/dxvk.$stage.spv" "$out/resources/"
    done
fi
if [[ -n ${WINETONG_TRIANGLE_FIXTURE_DIR:-} ]]; then
    triangle=$(realpath -e -- "$WINETONG_TRIANGLE_FIXTURE_DIR")
    mesa=$(realpath -e -- "${WINETONG_MESA_SOURCE:?Provide the pinned Mesa source for the triangle reference}")
    tessellator="$mesa/src/gallium/auxiliary/tessellator"
    mkdir -p -- "$out/triangle"
    python3 "$tests/convert-dxvk-isoline-probe.py" --triangle "$triangle" "$out/triangle"
    for stage in vert tesc tese frag; do
        spirv-val --target-env vulkan1.3 "$triangle/dxvk.$stage.spv"
        install -m 0644 "$triangle/dxvk.$stage.spv" "$out/triangle/"
    done
    "${CXX:-c++}" -std=c++17 -O2 -I"$mesa/include" -I"$mesa/src" -I"$tessellator" \
        "$tests/triangle-domain-table.cpp" "$tessellator/tessellator.cpp" -o "$out/triangle-domain-table"
    "$out/triangle-domain-table" > "$out/triangle/triangle-domain.bin"
fi
"${GLSLC:-glslc}" --target-env=vulkan1.3 -O "$venus_tests/venus-isoline-execution.vert" -o "$out/replay.vert.spv"
"${GLSLC:-glslc}" --target-env=vulkan1.3 -O -DINSTANCED_REPLAY "$venus_tests/venus-isoline-execution.vert" -o "$out/instances.vert.spv"
"${GLSLC:-glslc}" --target-env=vulkan1.3 -O "$venus_tests/venus-indirect-batches.comp" -o "$out/batches.comp.spv"
for shader in replay.vert instances.vert batches.comp; do
    spirv-val --target-env vulkan1.3 "$out/$shader.spv"
done

"${WINETONG_AMD64_CLANG:-clang}" --target=x86_64-linux-gnu --sysroot="$sysroot" -fuse-ld=lld \
    -std=c11 -O2 -Wall -Wextra -Werror -pthread -nostdlib -no-pie -Wl,--dynamic-linker,/lib64/ld-linux-x86-64.so.2 \
    -Wl,-z,max-page-size=4096 "$lib/crt1.o" "$lib/crti.o" -L"$lib" "$venus_tests/venus-isoline-execution.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-isoline-execution"

for stage in vert frag; do
    name=venus-msaa-secondary-statistics.$stage
    "${GLSLC:-glslc}" --target-env=vulkan1.3 -O "$tests/$name" -o "$out/$name.spv"
    spirv-val --target-env vulkan1.3 "$out/$name.spv"
done
for stage in vert geom; do
    name=venus-msaa-secondary-full.$stage
    "${GLSLC:-glslc}" --target-env=vulkan1.3 -O "$tests/$name" -o "$out/$name.spv"
    spirv-val --target-env vulkan1.3 "$out/$name.spv"
done
"${GLSLC:-glslc}" --target-env=vulkan1.3 -O -DVN_MSAA_VERTEX_INPUT "$venus_tests/venus-msaa-secondary-full.vert" \
    -o "$out/venus-msaa-secondary-input.vert.spv"
spirv-val --target-env vulkan1.3 "$out/venus-msaa-secondary-input.vert.spv"
"${GLSLC:-glslc}" --target-env=vulkan1.3 -O -DVN_MSAA_DEPTH_RESOLVE "$venus_tests/venus-msaa-secondary-statistics.frag" \
    -o "$out/venus-msaa-secondary-depth.frag.spv"
spirv-val --target-env vulkan1.3 "$out/venus-msaa-secondary-depth.frag.spv"
name=venus-msaa-secondary-indirect.comp
"${GLSLC:-glslc}" --target-env=vulkan1.2 -O "$tests/$name" -o "$out/$name.spv"
spirv-val --target-env vulkan1.3 "$out/$name.spv"
"${WINETONG_AMD64_CLANG:-clang}" --target=x86_64-linux-gnu --sysroot="$sysroot" -fuse-ld=lld \
    -std=c11 -O2 -Wall -Wextra -Werror -nostdlib -no-pie -Wl,--dynamic-linker,/lib64/ld-linux-x86-64.so.2 \
    -Wl,-z,max-page-size=4096 "$lib/crt1.o" "$lib/crti.o" -L"$lib" "$venus_tests/venus-msaa-secondary-statistics.c" \
    -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/venus-msaa-secondary-statistics"
