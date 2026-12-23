# SPDX-License-Identifier: GPL-2.0-or-later
# Shared definition of the renderer prefix contract. Source this file.
#
# build-virgl-deps.sh records the manifest digest and the digest of the local
# patch files in renderer-contract.txt; check-prefix.sh recomputes both for a
# built prefix through the same functions. Keep the patch list here only.
#
# The digest covers each patch's base name and content, in contract order.

_VIRGL_DEPS_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)

# virgl_local_patches MODE CHAIN
#   MODE   venus or plain
#   CHAIN  non-empty when the pinned Kernarium vrend chain is applied
virgl_local_patches()
{
    local dir=$_VIRGL_DEPS_DIR
    if [[ -n $2 ]]; then
        printf '%s\n' "$dir/virglrenderer-vrend-storage-failure.patch" \
            "$dir/virglrenderer-host-shared-memory.patch" \
            "$dir/virglrenderer-vrend-buffer-storage-needs-pinned-memory.patch"
    fi
    printf '%s\n' "$dir/virglrenderer-gles-sysval-uniforms.patch" \
        "$dir/virglrenderer-gles-conditional-render.patch" \
        "$dir/virglrenderer-gles-logicop-cbuf-output.patch"
    if [[ -n $2 ]]; then
        printf '%s\n' "$dir/virglrenderer-gles-integer-vertex-inputs.patch"
    fi
    if [[ $1 == venus ]]; then
        printf '%s\n' "$dir/virglrenderer-in-process-shmem.patch" \
            "$dir/virglrenderer-in-process-native-memory.patch" \
            "$dir/virglrenderer-in-process-native-images.patch" \
            "$dir/virglrenderer-in-process-native-prime.patch" \
            "$dir/virglrenderer-in-process-native-wsi.patch" \
            "$dir/virglrenderer-in-process-native-import.patch" \
            "$dir/virglrenderer-in-process-native-egl-image.patch" \
            "$dir/virglrenderer-venus-required-handle.patch" \
            "$dir/virglrenderer-in-process-native-prime-buffer.patch" \
            "$dir/virglrenderer-in-process-native-reader-fences.patch" \
            "$dir/virglrenderer-venus-xfb-stream-zero.patch"
    fi
    printf '%s\n' "$dir/virglrenderer-vrend-copy-transfer-finish.patch" \
        "$dir/libepoxy-ohos.patch"
}

# virgl_local_patches_sha256 MODE CHAIN — digest of the local patch files.
virgl_local_patches_sha256()
{
    local patch digest line lines=
    while IFS= read -r patch; do
        digest=$(sha256sum -- "$patch") || return 1
        line=$(printf '%s %s' "$(basename -- "$patch")" "${digest%% *}")
        lines+=$line$'\n'
    done < <(virgl_local_patches "$@")
    printf '%s' "$lines" | sha256sum | cut -d' ' -f1
}

# virgl_selection_sha256 — digest of the reviewed manifest.
virgl_selection_sha256()
{
    (cd -- "$_VIRGL_DEPS_DIR" && sha256sum kernarium-virglrenderer.tsv | cut -d' ' -f1)
}
