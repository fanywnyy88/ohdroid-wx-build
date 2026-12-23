#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s ARCHIVE_DIR NEW_SOURCE_DIR\n' "$0" >&2
    exit 2
fi

scripts=$(cd -- "$(dirname -- "$0")" && pwd -P)
archives=$(realpath -m -- "$1")
source_dir=$(realpath -m -- "$2")
tess_vertex_fixture=
tess_build=${UML_VENUS_TESS_EXECUTION_BUILD:-0}
queue_build=${UML_VENUS_QUEUE_DIAGNOSTIC:-0}
if [[ -n ${UML_VENUS_TESS_EXECUTION_VERTEX_FIXTURE:-} ]]; then
    tess_vertex_fixture=$(realpath -e -- "$UML_VENUS_TESS_EXECUTION_VERTEX_FIXTURE")
    tess_build=1
fi
if [[ $tess_build == 1 ]]; then
    queue_build=1
fi
if [[ -e $source_dir ]]; then
    printf 'source directory already exists: %s\n' "$source_dir" >&2
    exit 2
fi
base_url=https://archive.ubuntu.com/ubuntu/pool/main/m/mesa
mkdir -p -- "$archives"
while IFS=$'\t' read -r name checksum url; do
    [[ $name && $name != \#* ]] || continue
    if [[ ! -f $archives/$name ]]; then
        curl --fail --silent --show-error --location --retry 2 "${url:-$base_url/$name}" -o "$archives/$name.part"
        printf '%s  %s\n' "$checksum" "$archives/$name.part" | sha256sum -c
        mv -- "$archives/$name.part" "$archives/$name"
    fi
    printf '%s  %s\n' "$checksum" "$archives/$name" | sha256sum -c
done < "$scripts/sources.tsv"

mkdir -p -- "$source_dir"
tar -xf "$archives/mesa_26.0.8.orig.tar.xz" --strip-components=1 -C "$source_dir"
tar -xf "$archives/mesa_26.0.8-1ubuntu0.3.debian.tar.xz" -C "$source_dir"
while read -r patch_name; do
    [[ $patch_name && $patch_name != \#* ]] || continue
    (cd "$source_dir" && GIT_CEILING_DIRECTORIES="$(dirname -- "$source_dir")" \
        git apply --no-index "$source_dir/debian/patches/$patch_name")
done < "$source_dir/debian/patches/series"

(
    cd "$source_dir"
    export GIT_CEILING_DIRECTORIES="$(dirname -- "$source_dir")"
    git apply --no-index "$scripts/bcn-transfer.patch" "$scripts/bcn-decode.patch"
    git apply --no-index "$scripts/d3d9-trial.patch"
    git apply --no-index "$scripts/bcn-view-formats.patch"
    git apply --no-index "$scripts/blend-pipeline.patch"
    git apply --no-index "$scripts/blend-render.patch"
    git apply --no-index "$scripts/d3d10-trial.patch"
    git apply --no-index "$scripts/blend-unorm-depth.patch"
    git apply --no-index "$scripts/xfb-position.patch"
    git apply --no-index "$scripts/xfb-order.patch"
    git apply --no-index "$scripts/xfb-streams.patch"
    git apply --no-index "$scripts/xfb-capture.patch"
    git apply --no-index "$scripts/xfb-cursors.patch"
    git apply --no-index "$scripts/xfb-queries.patch"
    git apply --no-index "$scripts/xfb-pipeline-log.patch"
    git apply --no-index "$scripts/xfb-static-stride.patch"
    git apply --no-index "$scripts/xfb-rendering.patch"
    git apply --no-index "$scripts/xfb-point-raster.patch"
    git apply --no-index "$scripts/int64-lowering.patch"
    git apply --no-index "$scripts/int64-inline.patch"
    git apply --no-index "$scripts/int64-specialization.patch"
    git apply --no-index "$scripts/xfb-primitive-bound.patch"
    git apply --no-index "$scripts/tess-isoline.patch"
    git apply --no-index "$scripts/tess-isoline-pipeline.patch"
    git apply --no-index "$scripts/depth-copy-offset.patch"
    git apply --no-index "$scripts/geometry-clip.patch"
    git apply --no-index "$scripts/viewport-zero.patch"
    git apply --no-index "$scripts/viewport-runtime.patch"
    git apply --no-index "$scripts/viewport-dxvk.patch"
    git apply --no-index "$scripts/shader-tile-image.patch"
    git apply --no-index "$scripts/logic-op-tile.patch"
    git apply --no-index "$scripts/vertex-replay.patch"
    git apply --no-index "$scripts/vertex-replay-driver.patch"
    git apply --no-index "$scripts/vertex-replay-buffer-reuse.patch"
    git apply --no-index "$scripts/vertex-replay-inputs.patch"
    git apply --no-index "$scripts/vertex-replay-indexed.patch"
    git apply --no-index "$scripts/vertex-replay-restart.patch"
    git apply --no-index "$scripts/vertex-replay-indirect.patch"
    git apply --no-index "$scripts/vertex-replay-indirect-restart.patch"
    git apply --no-index "$scripts/blend-coherent-tile.patch"
    git apply --no-index "$scripts/blend-operations.patch"
    git apply --no-index "$scripts/rgba4-image-alias.patch"
    git apply --no-index "$scripts/icd-thread-lifetime.patch"
    git apply --no-index "$scripts/xfb-indirect.patch"
    git apply --no-index "$scripts/maintenance6-commands.patch"
    git apply --no-index "$scripts/maintenance6-null-index.patch"
    git apply --no-index "$scripts/maintenance6-buffer-bind-status.patch"
    git apply --no-index "$scripts/maintenance6-image-bind-status.patch"
    git apply --no-index "$scripts/load-none-color.patch"
    git apply --no-index "$scripts/load-none-depth.patch"
    git apply --no-index "$scripts/compute-statistics.patch"
    git apply --no-index "$scripts/compute-statistics-indirect.patch"
    git apply --no-index "$scripts/input-assembly-statistics.patch"
    git apply --no-index "$scripts/input-assembly-indirect-statistics.patch"
    git apply --no-index "$scripts/input-assembly-restart-statistics.patch"
    git apply --no-index "$scripts/fragment-statistics.patch"
    git apply --no-index "$scripts/tessellation-control-statistics.patch"
    git apply --no-index "$scripts/geometry-invocation-statistics.patch"
    git apply --no-index "$scripts/geometry-indirect-draws.patch"
    git apply --no-index "$scripts/geometry-output-statistics.patch"
    git apply --no-index "$scripts/clipping-input-statistics.patch"
    git apply --no-index "$scripts/clipping-output-statistics.patch"
    git apply --no-index "$scripts/query-feedback-lifecycle.patch"
    if [[ $queue_build == 1 ]]; then
        git apply --no-index "$scripts/ordered-submit-diagnostic.patch"
        git apply --no-index "$scripts/ordered-record-diagnostic.patch"
        git apply --no-index "$scripts/ordered-runtime-batches-diagnostic.patch"
        git apply --no-index "$scripts/ordered-logical-instance-diagnostic.patch"
        install -m 0644 "$scripts/vn_ordered_submit.inc" "$scripts/vn_ordered_submit_info.h" "$scripts/vn_ordered_record.inc" \
            "$scripts/vn_ordered_instance.inc" src/virtio/vulkan/
    fi
    if [[ $tess_build == 1 ]]; then
        git apply --no-index "$scripts/ordered-tessellation-diagnostic.patch"
        git apply --no-index "$scripts/ordered-tessellation-statistics-diagnostic.patch" "$scripts/tessellation-runtime-lowering.patch"
        git apply --no-index "$scripts/tessellation-uniform-buffers.patch"
        install -m 0644 "$scripts/vn_tess_execution.h" "$scripts/vn_tess_execution_pipeline.inc" \
            "$scripts/vn_tess_execution_record.inc" "$scripts/vn_tess_batch_layout.h" \
            "$scripts/vn_tess_domain.h" "$scripts/vn_tess_lower.c" "$scripts/vn_tess_lower.h" src/virtio/vulkan/
    fi
    if [[ $queue_build == 1 ]]; then
        git apply --no-index "$scripts/ordered-occlusion.patch"
        git apply --no-index "$scripts/ordered-transform-feedback.patch"
        git apply --no-index "$scripts/ordered-stream-queries.patch"
        git apply --no-index "$scripts/ordered-query-coexistence.patch"
        git apply --no-index "$scripts/ordered-query-transfer-copy.patch"
    fi
    if [[ $tess_build == 1 ]]; then
        git apply --no-index "$scripts/ordered-tessellation-draw-entries.patch"
        git apply --no-index "$scripts/ordinary-draw-statistics.patch"
        git apply --no-index "$scripts/ordinary-geometry-statistics.patch"
        git apply --no-index "$scripts/ordinary-geometry-position.patch"
    fi
    if [[ $queue_build == 1 ]]; then
        git apply --no-index "$scripts/ordered-multiple-draws.patch"
        git apply --no-index "$scripts/ordered-stream-range-resume.patch"
        git apply --no-index "$scripts/ordered-legacy-submit.patch"
        git apply --no-index "$scripts/ordered-submit-groups.patch"
    fi
    git apply --no-index "$scripts/xfb-byte-count-shader.patch"
    if [[ $tess_build == 1 ]]; then
        git apply --no-index "$scripts/ordinary-multidraw-statistics.patch"
    fi
    git apply --no-index "$scripts/xfb-byte-count-draw.patch"
    if [[ $tess_build == 1 ]]; then
        git apply --no-index "$scripts/msaa-secondary-statistics.patch"
        git apply --no-index "$scripts/ordinary-statistics-diagnostics.patch"
        git apply --no-index "$scripts/msaa-secondary-vertex-replay.patch"
        git apply --no-index "$scripts/msaa-secondary-indirect.patch"
        git apply --no-index "$scripts/msaa-secondary-blend.patch"
        git apply --no-index "$scripts/msaa-secondary-attachments.patch"
        git apply --no-index "$scripts/vertex-replay-push-constant-ranges.patch"
        git apply --no-index "$scripts/vertex-replay-position-block.patch"
        git apply --no-index "$scripts/vertex-replay-geometry-bind-order.patch"
        git apply --no-index "$scripts/geometry-statistics-capture-cursor.patch"
        git apply --no-index "$scripts/ordinary-clipping-capture-cursor.patch"
        git apply --no-index "$scripts/ordinary-counted-draw-statistics.patch"
        git apply --no-index "$scripts/msaa-query-publication-diagnostics.patch"
        git apply --no-index "$scripts/ordinary-direct-multidraw-statistics.patch"
        git apply --no-index "$scripts/msaa-secondary-counted-indirect.patch"
        git apply --no-index "$scripts/msaa-query-readback-diagnostics.patch"
        git apply --no-index "$scripts/msaa-query-batch-feedback.patch"
        git apply --no-index "$scripts/ordinary-replay-position-clipping.patch"
        git apply --no-index "$scripts/msaa-inline-query-resolve.patch"
        git apply --no-index "$scripts/ordered-indirect-count.patch"
        git apply --no-index "$scripts/ordered-ordinary-count.patch"
        git apply --no-index "$scripts/ordered-ordinary-graphics-state.patch"
        git apply --no-index "$scripts/ordered-draw-index.patch"
        git apply --no-index "$scripts/ordered-count-native-fallback.patch"
        git apply --no-index "$scripts/ordered-count-instance-batches.patch"
    fi
    git apply --no-index "$scripts/xfb-geometry-input-position.patch"
    git apply --no-index "$scripts/indirect-count-copy.patch"
    git apply --no-index "$scripts/rendering-depth-stencil-clear.patch"
    if [[ $tess_build == 1 ]]; then
        git apply --no-index "$scripts/ordinary-count-occlusion.patch"
        git apply --no-index "$scripts/ordered-count-instance-inputs.patch"
    fi
    git apply --no-index "$scripts/graphics-compat-profile.patch"
)
venus="$source_dir/src/virtio/vulkan"
if [[ $tess_build == 1 ]]; then
    fixture_match=0
    fixture_args=()
    if [[ -n $tess_vertex_fixture ]]; then
        fixture_match=1
        fixture_args=("$tess_vertex_fixture")
    fi
    printf '/* SPDX-License-Identifier: MIT */\n#define VN_TESS_EXECUTION_BUILD 1\n#define VN_TESS_EXECUTION_FIXTURE_MATCH %d\n' \
        "$fixture_match" > "$venus/vn_tess_execution_build.h"
    bash "$scripts/build-tessellation-execution-shaders.sh" "$source_dir" \
        "${fixture_args[@]}" "$venus/vn_tessellation_shaders.h"
fi
install -m 0644 "$scripts/vn_bcn.c" "$scripts/vn_bcn.h" "$scripts/compile-bcn-shaders.py" "$venus/"
install -m 0644 "$scripts/vn_blend.c" "$scripts/vn_blend.h" "$venus/"
install -m 0644 "$scripts/vn_rgba4.h" "$venus/"
install -m 0644 "$scripts/vn_logic_op.c" "$scripts/vn_logic_op.h" "$venus/"
install -m 0644 "$scripts/vn_vertex_replay.c" "$scripts/vn_vertex_replay.h" "$venus/"
install -m 0644 "$scripts/vn_vertex_replay_runtime.c" "$scripts/vn_vertex_replay_runtime.h" "$venus/"
install -m 0644 "$scripts/vertex-index.vert" "$scripts/vertex-restart.comp" "$scripts/vertex-indirect.comp" "$venus/"
install -m 0644 "$scripts/vn_xfb_position.c" "$scripts/vn_xfb_position.h" "$venus/"
install -m 0644 "$scripts/vn_xfb_streams.c" "$scripts/vn_xfb_streams.h" "$venus/"
install -m 0644 "$scripts/vn_xfb_capture.c" "$scripts/vn_xfb_capture.h" "$scripts/xfb-scatter.comp" "$venus/"
install -m 0644 "$scripts/vn_xfb_vertex.c" "$scripts/vn_xfb_vertex.h" "$venus/"
install -m 0644 "$scripts/vn_int64.c" "$scripts/vn_int64.h" "$venus/"
install -m 0644 "$scripts/vn_tess_isoline.c" "$scripts/vn_tess_isoline.h" "$venus/"
install -m 0644 "$scripts/vn_geometry_clip.c" "$scripts/vn_geometry_clip.h" "$venus/"
install -m 0644 "$scripts/vn_viewport.c" "$scripts/vn_viewport.h" "$scripts/vn_viewport_lower.c" "$venus/"
install -m 0644 "$scripts/vn_viewport_runtime.c" "$scripts/vn_viewport_runtime.h" "$venus/"
install -m 0644 "$scripts/vn_blend_render.c" "$scripts/vn_blend_render.h" "$scripts/blend-transfer.comp" "$venus/"
install -m 0644 "$scripts/vn_load_none.c" "$scripts/vn_load_none.h" "$venus/"
install -m 0644 "$scripts/vn_compute_statistics.c" "$scripts/vn_compute_statistics.h" "$venus/"
install -m 0644 "$scripts/vn_compute_statistics_runtime.c" "$scripts/vn_compute_statistics_runtime.h" "$scripts/compute-statistics.comp" "$scripts/statistics-restart.comp" "$scripts/vn_fragment_statistics.c" "$venus/"
install -m 0644 "$scripts/indirect-draw-mask.comp" "$scripts/vn_indirect_count.h" "$venus/"
install -m 0644 "$scripts/xfb-byte-count.comp" "$venus/"
install -m 0644 "$scripts/clipping-statistics.comp" "$scripts/vn_clipping_statistics.h" "$venus/"
mkdir -- "$venus/bcn_shaders"
tar -xf "$archives/bcn-layer-50993a2.tar.gz" --strip-components=2 -C "$venus/bcn_shaders" --wildcards \
    '*/src/s3tc.comp' '*/src/rgtc.comp' '*/src/bc6.comp' '*/src/bc7.comp' '*/src/rgtc.h' '*/src/bitextract.h'
tar -xf "$archives/bcn-layer-50993a2.tar.gz" --strip-components=1 -C "$venus/bcn_shaders" --wildcards '*/LICENSE'
