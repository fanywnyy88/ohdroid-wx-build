#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 2 || $# > 3 )); then
    printf 'usage: %s MESA_SOURCE OUTPUT_DIRECTORY [AMD64_SYSROOT]\n' "$0" >&2
    exit 2
fi
tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
venus=$(realpath -e "$tests/..")
mesa=$(realpath -e -- "$1")
out=$(realpath -m -- "$2")
mkdir -p -- "$out"

compile_probe() {
    "${GLSLC:-glslc}" --target-env=vulkan1.3 "-fshader-stage=$1" "-DPATCH_PROBE_$2" \
        "$tests/venus-variable-patch.glsl" -o "$3"
}
compile_probe vert VERTEX "$out/patch.vert.spv"
compile_probe vert NATIVE_INPUT "$out/native-input.vert.spv"
compile_probe tesc CONTROL "$out/patch.tesc.spv"
compile_probe tese EVALUATION "$out/evaluation.spv"
compile_probe frag FRAGMENT "$out/patch.frag.spv"

# Use DXVK's standalone Position interface instead of GLSL's built-in block.
spirv-dis "$out/evaluation.spv" -o "$out/evaluation.spvasm"
test "$(grep -c 'OpDecorate %position Location 2$' "$out/evaluation.spvasm")" = 1
sed -i 's/OpDecorate %position Location 2$/OpDecorate %position BuiltIn Position/' "$out/evaluation.spvasm"
spirv-as --target-env vulkan1.3 "$out/evaluation.spvasm" -o "$out/patch.tese.spv"

"${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -I"$mesa/src" -DWINETONG_TESS_NATIVE_INPUT_PROBE \
    "$tests/venus-tessellation-lowering.c" "$venus/vn_tess_lower.c" "$venus/vn_xfb_position.c" \
    "$venus/vn_vertex_replay.c" -o "$out/lower"
"$out/lower" --patch-control-points 3 "$out/patch.tesc.spv" "$out/patch.tese.spv" \
    "$out/ubo-control.comp.spv" "$out/ubo-evaluation.comp.spv"
"$out/lower" --patch-control-points 3 --vertex "$out/patch.vert.spv" "$out/input.comp.spv"
"$out/lower" --patch-control-points 3 --capture-vertex "$out/native-input.vert.spv" \
    "$out/native-capture.vert.spv" "$out/native-input.comp.spv"

"${GLSLC:-glslc}" --target-env=vulkan1.3 -I "$venus" -O "$venus/tessellation-raster.vert" -o "$out/raster.vert.spv"
"${GLSLC:-glslc}" --target-env=vulkan1.3 -I "$venus" -O "$venus/tessellation-batch-statistics.comp" -o "$out/statistics.comp.spv"
bash "$venus/build-tessellation-domain.sh" "$mesa" "$out/domain.comp.spv"
for shader in "$out"/*.spv; do
    spirv-val --target-env vulkan1.3 "$shader"
done

"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -pthread "$tests/venus-isoline-execution.c" -l:libvulkan.so.1 -o "$out/probe"
if [[ -n ${3:-} ]]; then
    sysroot=$(realpath -e -- "$3")
    lib="$sysroot/usr/lib/x86_64-linux-gnu"
    "${UML_VENUS_CC:-clang}" --target=x86_64-linux-gnu --sysroot="$sysroot" --ld-path="${UML_VENUS_LD:-ld.lld}" \
        -std=c11 -O2 -Wall -Wextra -Werror -pthread -nostdlib -no-pie -Wl,--dynamic-linker,/lib64/ld-linux-x86-64.so.2 \
        -Wl,-z,max-page-size=4096 "$lib/crt1.o" "$lib/crti.o" -L"$lib" "$tests/venus-isoline-execution.c" \
        -Wl,-l:libvulkan.so.1 -lc "$lib/crtn.o" -o "$out/probe-amd64"
fi
printf 'Run from %s with an ICD that exposes tessellation and pipeline statistics\n' "$out"
printf '%s\n' './probe --runtime-patch-control-points [--padded-input|--native-input|--instance-divisor 0|1|2]'
if [[ -n ${3:-} ]]; then
    printf '%s\n' 'VN_DEBUG=compute_statistics,ordered_submit,ordered_record,ordered_batch,tess_execution MESA_LOG_LEVEL=debug ./probe-amd64 --runtime-patch-control-points'
fi
