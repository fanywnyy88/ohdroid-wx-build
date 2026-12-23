#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s MESA_SOURCE OUTPUT_SPIRV\n' "$0" >&2
    exit 2
fi

scripts=$(cd -- "$(dirname -- "$0")" && pwd -P)
mesa=$(realpath -e -- "$1")
out=$(realpath -m -- "$2")
work=$(mktemp -d)
trap 'rm -r -- "$work"' EXIT

source="$mesa/src/poly/cl/tessellator.h"
printf '%s  %s\n' 'dc643777f906c66a6dac79d7f738179076501121a575598a1e7225ab3b694005' "$source" | sha256sum --check --status
install -m 0644 "$source" "$work/tessellation-domain.glsl"
(cd "$work" && git apply --no-index -p0 "$scripts/tessellation-domain-glsl.patch")
"${GLSLC:-glslc}" --target-env=vulkan1.3 -I "$work" -O "$scripts/tessellation-domain.comp" -o "$work/tessellation-domain.spv"
spirv-val --target-env vulkan1.3 "$work/tessellation-domain.spv"
install -m 0644 "$work/tessellation-domain.spv" "$out"
# The shader embeds the Mesa Poly implementation.
sed -n '1,/^[[:space:]]*\*\//p' "$source" > "${out%.spv}.LICENSE"
