#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the OHOS virglrenderer and libepoxy prefix from pinned sources.
#
# Usage:
#   bash runtime/display/virgl-deps/build-virgl-deps.sh [--venus] \
#       [--vrend-chain KERNARIUM_CHECKOUT] OHOS_NDK NEW_BUILD_DIRECTORY
#
# --venus                 Build the Venus (Vulkan) renderer and apply the
#                         in-process native memory, prime and fence patches.
#                         Requires --vrend-chain.
# --vrend-chain DIR       Apply the pinned Kernarium vrend/virgl patch chain
#                         (the host-GL-generic part of
#                         DIR/dependencies/patches/virglrenderer) before the
#                         OHOS patches. The Android guest's gralloc buffers
#                         are Virgl blobs backed by host shared memory; the
#                         chain is what serves them. The in-process patches
#                         are generated against that chain.
# OHOS_NDK                HarmonyOS NDK root
# NEW_BUILD_DIRECTORY     Created by this script; the prefix lands in
#                         NEW_BUILD_DIRECTORY/prefix
set -euo pipefail

venus=false
chain=""
while (( $# > 0 )); do
    case $1 in
    --venus) venus=true; shift ;;
    --vrend-chain) chain=$(realpath -- "$2"); shift 2 ;;
    *) break ;;
    esac
done
if (( $# != 2 )); then
    printf 'usage: %s [--venus --vrend-chain KERNARIUM_CHECKOUT] OHOS_NDK NEW_BUILD_DIRECTORY\n' "$0" >&2
    exit 2
fi
if [[ $venus == true && -z $chain ]]; then
    printf -- '--venus needs --vrend-chain: the in-process patches are generated against the upstream chain\n' >&2
    exit 2
fi
if [[ $venus == false && -n $chain ]]; then
    printf -- '--vrend-chain needs --venus: the chain shares the in-process shmem allocator\n' >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
manifest="$here/kernarium-virglrenderer.tsv"
# The contract's digests come from the shared definition: check-prefix.sh
# recomputes them for a built prefix through the same functions.
source "$here/contract.sh"
ndk=$(cd -- "$1" && pwd -P)
mkdir -- "$2"
work=$(cd -- "$2" && pwd -P)
epoxy_rev=c84bc9459357a40e46e2fec0408d04fbdde2c973
virgl_rev=e0a1caf3b147bb26dfe524dbb85ded1177e7e49e
mode=plain
if [[ $venus == true ]]; then
    mode=venus
fi

if [[ -n ${GH_TOKEN:-} ]]; then
    # codeload.github.com rate-limits the shared runner IP; fetch the pinned
    # commit over git instead and verify the content after checkout.
    git init -q "$work/libepoxy-$epoxy_rev"
    git -C "$work/libepoxy-$epoxy_rev" remote add origin https://github.com/anholt/libepoxy.git
    git -C "$work/libepoxy-$epoxy_rev" fetch --depth 1 origin "$epoxy_rev"
    git -C "$work/libepoxy-$epoxy_rev" checkout -q FETCH_HEAD
    test "$(git -C "$work/libepoxy-$epoxy_rev" rev-parse HEAD)" = "$epoxy_rev"
else
    curl -fsSL --retry 2 "https://codeload.github.com/anholt/libepoxy/tar.gz/$epoxy_rev" -o "$work/libepoxy.tar.gz"
fi
for attempt in 1 2 3; do
    if curl -fsSL --retry 2 "https://gitlab.freedesktop.org/virgl/virglrenderer/-/archive/$virgl_rev/virglrenderer-$virgl_rev.tar.gz" \
            -o "$work/virglrenderer.tar.gz" &&
        printf '%s  virglrenderer.tar.gz\n' 42414dc0ba6fc9b37f12b9cc507f827fd27b832b4ab74905d375b4a1330ba89b |
            (cd "$work" && sha256sum -c - >/dev/null); then
        break
    fi
    printf 'virglrenderer.tar.gz attempt %d did not verify, retrying\n' "$attempt" >&2
    sleep 5
done
(
    cd "$work"
    if [[ -z ${GH_TOKEN:-} ]]; then
        printf '%s  libepoxy.tar.gz\n' f12bdba216b7188717376212e524ee03264a643563d71cc1b71bfa93a6f5c024 | sha256sum -c
        tar -xf libepoxy.tar.gz
    fi
    printf '%s  virglrenderer.tar.gz\n' 42414dc0ba6fc9b37f12b9cc507f827fd27b832b4ab74905d375b4a1330ba89b | sha256sum -c
    tar -xf virglrenderer.tar.gz
)
epoxy="$work/libepoxy-$epoxy_rev"
if [[ -n ${GH_TOKEN:-} ]]; then
    printf '%s  meson.build\n' fd65cb3ac94480956191020a5f624ee4d1144b09b4adc2e422ad1c210f33fbb3 | (cd "$epoxy" && sha256sum -c)
    printf '%s  src/dispatch_common.c\n' 56b503e79f65ac674bd5b62ca58065f72a08e261347819cd2a186077d03ebaeb | (cd "$epoxy" && sha256sum -c)
fi
virgl="$work/virglrenderer-$virgl_rev"
if [[ $venus == true ]]; then
    # venus-protocol v1.1.3, the version requested by this virglrenderer revision.
    protocol_rev=ca19b6358d7cc491bc3e4de76f04c6700876a8fa
    git init -q "$work/venus-protocol"
    git -C "$work/venus-protocol" remote add origin https://gitlab.freedesktop.org/virgl/venus-protocol.git
    git -C "$work/venus-protocol" fetch --depth 1 origin "$protocol_rev"
    git -C "$work/venus-protocol" checkout -q FETCH_HEAD
    test "$(git -C "$work/venus-protocol" rev-parse HEAD)" = "$protocol_rev"
    protocol_source="$virgl/subprojects/venus-protocol-1.1.3"
    mkdir "$protocol_source"
    git -C "$work/venus-protocol" archive "$protocol_rev" | tar -x -C "$protocol_source"
fi

apply() {
    GIT_CEILING_DIRECTORIES="$work" git -C "$virgl" apply --no-index "$@"
}
# The OHOS patches were written against the pristine tree; after the upstream
# chain their context is one line off in a few hunks, so place them with a
# single context line (the validated order of the chain above).
ohos_apply() {
    if [[ -n $chain ]]; then
        apply -C1 "$@"
    else
        apply "$@"
    fi
}

# The reviewed selection is fixed in kernarium-virglrenderer.tsv. The helper
# extracts the selected patch bodies from the pinned Kernarium commit and
# verifies their order and blob hashes; the checkout's working tree is not
# used. Skipped on purpose: the venus-* and Metal patches (Apple host), the
# Darwin shm fallbacks, the memory ledger chain and the idle-tracker trim. The
# YUV plane sampler is applied as the local port below, without its presenter
# hunk.
if [[ -n $chain ]]; then
    series_dir="$work/kernarium-series"
    bash "$here/prepare-kernarium-series.sh" "$chain" "$series_dir"
    while IFS= read -r patch; do
        apply "$series_dir/patches/$patch" ||
            { printf 'Upstream patch does not apply: %s\n' "$patch" >&2; exit 1; }
    done < "$series_dir/series.txt"
    # The upstream YUV plane sampler (Kernarium
    # dependencies/patches/virglrenderer/vrend-sample-the-planes-of-a-YUV-
    # picture-packed-into-one-image.patch at the pinned revision), with the
    # presenter hunk dropped: it calls into the Metal texture path, which this
    # chain skips. The image's minigbm keeps the camera's and the codecs' YUV
    # buffers as the bytes of one R8 image, and the renderer samples the luma
    # or a chroma plane only when it can make the plane textures.
    apply "$here/virglrenderer-vrend-packed-yuv.patch"
    # The chain calls vrend_storage_refused() and vrend_drain_gl_errors(),
    # which upstream defines in vrend-report-a-storage-failure-as-ENOMEM.
    # That patch is generated after the Metal-texture patches this chain
    # skips, so the ported copy below drops the hunk that touches their code
    # and keeps the rest, including the YUV plane creation, verbatim.
    apply "$here/virglrenderer-vrend-storage-failure.patch"
    apply "$here/virglrenderer-host-shared-memory.patch"
    # The chain offers coherent buffers to the guest by the GL vendor alone.
    # Only the pinned host pages export, so the capability follows the pin.
    ohos_apply "$here/virglrenderer-vrend-buffer-storage-needs-pinned-memory.patch"
fi

# Patch order is part of the contract: with the upstream chain in place the
# GLES patches go first; on the pristine tree they follow the in-process
# chain, as before (the non-venus host GPU probe build).
gles_patches=("$here/virglrenderer-gles-sysval-uniforms.patch"
    "$here/virglrenderer-gles-conditional-render.patch"
    "$here/virglrenderer-gles-logicop-cbuf-output.patch")
if [[ -n $chain ]]; then
    ohos_apply "${gles_patches[0]}"
    ohos_apply "${gles_patches[1]}"
    ohos_apply "${gles_patches[2]}"
    # This patch rewrites use_integer(), whose body the chain has already
    # extended, so it is generated against the chained tree and only applies
    # with the chain in place.
    ohos_apply "$here/virglrenderer-gles-integer-vertex-inputs.patch"
fi
if [[ $venus == true ]]; then
    ohos_apply "$here/virglrenderer-in-process-shmem.patch"
    ohos_apply "$here/virglrenderer-in-process-native-memory.patch"
    ohos_apply "$here/virglrenderer-in-process-native-images.patch"
    ohos_apply "$here/virglrenderer-in-process-native-prime.patch"
    ohos_apply "$here/virglrenderer-in-process-native-wsi.patch"
    ohos_apply "$here/virglrenderer-in-process-native-import.patch"
    ohos_apply "$here/virglrenderer-in-process-native-egl-image.patch"
fi
if [[ -z $chain ]]; then
    apply "${gles_patches[0]}"
    apply "${gles_patches[1]}"
    apply "${gles_patches[2]}"
fi
if [[ $venus == true ]]; then
    ohos_apply "$here/virglrenderer-venus-required-handle.patch"
    ohos_apply "$here/virglrenderer-in-process-native-prime-buffer.patch"
    ohos_apply "$here/virglrenderer-in-process-native-reader-fences.patch"
    ohos_apply "$here/virglrenderer-venus-xfb-stream-zero.patch"
fi
# The OHOS GLES driver can run the draw after a copy transfer against the
# pre-upload texture. Apply this last, so the hunk is placed on the final tree;
# the texture upload path is shared by the vrend and Venus builds.
ohos_apply "$here/virglrenderer-vrend-copy-transfer-finish.patch"
GIT_CEILING_DIRECTORIES="$work" git -C "$epoxy" apply --no-index "$here/libepoxy-ohos.patch"

tree_digest()
{
    (
        cd -- "$1"
        find . -type f ! -path '*/__pycache__/*' ! -name '*.pyc' -print0 |
            LC_ALL=C sort -z |
            xargs -0 sha256sum |
            sha256sum |
            cut -d' ' -f1
    )
}

local_digest=$(virgl_local_patches_sha256 "$mode" "$chain")
source_tree=$(tree_digest "$virgl")
expected_replay=
if [[ -n $chain ]]; then
    revision=$(sed -n 's/^revision=//p' "$manifest")
    upstream_tree=$(sed -n 's/^upstream_series_tree=//p' "$manifest")
    expected_replay=$(sed -n 's/^replay_tree=//p' "$manifest")
    selection_sha256=$(virgl_selection_sha256)
    if [[ -n $expected_replay && $source_tree != "$expected_replay" ]]; then
        printf 'Renderer source tree %s does not match replay_tree %s in %s\n' \
            "$source_tree" "$expected_replay" "$manifest" >&2
        exit 1
    fi
fi
{
    printf 'format=1\n'
    printf 'mode=%s\n' "$mode"
    printf 'virglrenderer=%s\n' "$virgl_rev"
    if [[ -n $chain ]]; then
        printf 'upstream=kernarium\n'
        printf 'revision=%s\n' "$revision"
        printf 'upstream_series_tree=%s\n' "$upstream_tree"
        printf 'selection_sha256=%s\n' "$selection_sha256"
        printf 'selected=%s\n' "$(wc -l < "$series_dir/series.txt")"
        printf 'venus_protocol=%s\n' "$protocol_rev"
    else
        printf 'upstream=none\n'
    fi
    printf 'local_patches_sha256=%s\n' "$local_digest"
    printf 'source_tree=%s\n' "$source_tree"
} > "$work/renderer-contract.txt"
if [[ -n $chain && -z $expected_replay ]]; then
    printf '[virgl-deps] %s has no replay_tree yet; record %s\n' "$manifest" "$source_tree"
fi

prefix="$work/prefix"
mkdir -p "$prefix/lib/pkgconfig"
cat >"$work/ohos.ini" <<MESON
[binaries]
c = ['$ndk/llvm/bin/aarch64-unknown-linux-ohos-clang', '--sysroot=$ndk/sysroot']
ar = '$ndk/llvm/bin/llvm-ar'
strip = '$ndk/llvm/bin/llvm-strip'
pkg-config = 'pkg-config'
[host_machine]
system = 'ohos'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
[properties]
needs_exe_wrapper = true
pkg_config_libdir = '$prefix/lib/pkgconfig'
MESON

options=(--cross-file "$work/ohos.ini" --prefix "$prefix" --libdir lib -Ddefault_library=static -Dbuildtype=release)
meson setup "$work/epoxy-build" "$epoxy" "${options[@]}" -Dglx=no -Degl=yes -Dx11=false -Dtests=false
meson install -C "$work/epoxy-build"

# The upstream products build the renderer with -Dcheck-gl-errors=false: a
# host GL error then only warns and never fails the guest's command. With the
# meson default (true) one GL error marks the vrend context as failed for
# good, and every later draw on it is refused (the Android guest's HWUI
# framebuffers hit GL_INVALID_FRAMEBUFFER_OPERATION this way).
meson setup "$work/virgl-build" "$virgl" "${options[@]}" --wrap-mode=nodownload \
    -Dcheck-gl-errors=false -Dtests=false -Dvideo=false \
    -Dplatforms=[] -Dvenus="$venus" -Dunstable-apis=true -Drender-server-mode=thread -Drender-server-worker=thread
meson introspect "$work/virgl-build" --buildoptions > "$work/meson-buildoptions.json"
if grep -q '^#define CHECK_GL_ERRORS' "$work/virgl-build/config.h"; then
    printf 'virglrenderer treats host GL errors as fatal; production builds disable that\n' >&2
    exit 1
fi
meson compile -C "$work/virgl-build"
# grep reads the whole listing (no -q): with pipefail an early exit would
# SIGPIPE nm and fail the pipeline on success.
if [[ -n $chain ]] && ! nm "$work/virgl-build/src/libvirglrenderer.a" 2>/dev/null | grep "virgl_host_shm_alloc" >/dev/null; then
    printf 'The renderer does not carry the host shared-memory helper the vrend chain needs\n' >&2
    exit 1
fi
meson install -C "$work/virgl-build"
nm "$prefix/lib/libvirglrenderer.a" > "$work/libvirglrenderer.nm.txt"
nm "$prefix/lib/libepoxy.a" > "$work/libepoxy.nm.txt"
install -m 644 "$virgl/src/virgl_hw.h" "$virgl/src/virgl_protocol.h" "$prefix/include/virgl/"
