#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

[[ $# == 1 ]] || { printf 'usage: %s OUTPUT-DIRECTORY\n' "$0" >&2; exit 2; }
tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
out=$1
mkdir -p -- "$out"

"${CC:-cc}" -O2 -std=c11 -Wall -Wextra -Werror "$tests/venus-tessellation-statistics.c" \
    "${VULKAN_LIBRARY:--lvulkan}" -o "$out/venus-tessellation-statistics"

shader() {
    local stage=$1 name=$2
    shift 2
    "${GLSLC:-glslc}" --target-env=vulkan1.3 -O -fshader-stage="$stage" "$@" \
        "$tests/venus-tessellation-statistics.glsl" -o "$out/$name.spv"
    if [[ -n ${SPIRV_VAL:-} ]]; then
        "$SPIRV_VAL" --target-env vulkan1.3 "$out/$name.spv"
    fi
}

shader vert vert -DTESS_VERTEX
for domain in triangles quads lines; do
    define="-DDOMAIN_${domain^^}"
    shader tesc "$domain.tesc" "$define" -DTESS_CONTROL
    shader tese "$domain.capture.tese" "$define" -DTESS_EVALUATION -DTESS_CAPTURE
    shader tese "$domain.points.tese" "$define" -DTESS_EVALUATION -DTESS_CAPTURE -DTESS_POINTS
    shader tese "$domain.plain.tese" "$define" -DTESS_EVALUATION
    shader geom "$domain.geom" "$define" -DTESS_GEOMETRY
done
