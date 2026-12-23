#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Prepare the canonical WineTong input tree from verified artifacts.
#
# Usage (repository root):
#   bash winetong/scripts/prepare-inputs.sh \
#       --media DIR --fex DIR --math DIR [--addons DIR] [--sysroot DIR] \
#       INPUTS_DIR
#
# INPUTS_DIR must not exist. It receives:
#   dxvk-2.6.2/     official DXVK 2.6.2 x32/x64 DLLs, LICENSE and hash lock
#   venus-icd/      libvulkan_virtio.so, virtio_icd.json and license files
#   wine-addons/    gecko/ and mono/ MSIs with the pinned SHA256SUMS
#   cursor/         cursors/ from the media's Xcursor theme
#   keep-alive/     keep-alive.exe (PE32+ x86-64)
#   fex/            FEXCore root for the FEX worker (build-x86-fex.sh output)
#   math/prefix/    SoftFloat and Cephes prefix for the x86 workers
#   venus-sysroot/  optional Ubuntu amd64 development sysroot
#   manifest.tsv    source paths, per-tree SHA256SUMS hashes and checks
#
# The media is the verified product media. The DXVK DLLs are checked against
# winetong/graphics/dxvk/release-2.6.2.sha256, the add-on MSIs against their
# pinned SHA256SUMS, and keep-alive against its PE header. The script only
# collects and verifies; it does not rebuild the inputs.
set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)

die() {
    printf '[winetong-inputs] error: %s\n' "$*" >&2
    exit 1
}

stage() {
    printf '[winetong-inputs] %s\n' "$*"
}

media= fex= math= addons= sysroot=
while (( $# > 0 )); do
    case $1 in
        --media) media=$2; shift 2 ;;
        --fex) fex=$2; shift 2 ;;
        --math) math=$2; shift 2 ;;
        --addons) addons=$2; shift 2 ;;
        --sysroot) sysroot=$2; shift 2 ;;
        -h|--help)
            awk 'NR == 1 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"
            exit 0
            ;;
        -*) die "unknown option: $1" ;;
        *) break ;;
    esac
done
(( $# == 1 )) || { printf 'usage: %s --media DIR --fex DIR --math DIR [--addons DIR] [--sysroot DIR] INPUTS_DIR\n' "$0" >&2; exit 2; }
out=$(realpath -m -- "$1")
[[ -n $media && -n $fex && -n $math ]] ||
    die '--media, --fex and --math are required'
[[ -d $media/rootfs ]] || die "missing product media rootfs: $media/rootfs"
[[ -d $fex ]] || die "missing FEX root: $fex"
[[ -d $math/lib && -d $math/include ]] || die "missing math prefix: $math"
if [[ -e $out ]]; then
    die "output directory already exists: $out"
fi
addons=${addons:-"$root/.build/winetong/wine-addons"}
[[ -d $addons ]] || die "missing Wine add-on cache: $addons"
if [[ -n $sysroot ]]; then
    [[ -d $sysroot ]] || die "missing Venus sysroot: $sysroot"
fi

media=$(realpath -- "$media")
fex=$(realpath -- "$fex")
math=$(realpath -- "$math")
addons=$(realpath -- "$addons")

mkdir -- "$out"
manifest="$out/manifest.tsv"
printf 'name\tsource\tsha256sums_sha256\tdetails\n' >"$manifest"

record_tree() {
    local name=$1 source=$2 details=${3:-} sums
    local directory="$out/$name"
    (
        cd -- "$directory"
        find . -type f ! -name SHA256SUMS -print0 | LC_ALL=C sort -z |
            xargs -0 -r sha256sum >SHA256SUMS
    )
    sums=$(sha256sum "$directory/SHA256SUMS")
    printf '%s\t%s\t%s\t%s\n' "$name" "$source" "${sums%% *}" "$details" >>"$manifest"
}

stage 'DXVK 2.6.2'
media_dxvk="$media/rootfs/usr/local/libexec/winetong-dxvk"
[[ -d $media_dxvk ]] || die "media does not carry DXVK: $media_dxvk"
cp -a -- "$media_dxvk" "$out/dxvk-2.6.2"
(
    cd -- "$out/dxvk-2.6.2"
    sha256sum -c "$root/winetong/graphics/dxvk/release-2.6.2.sha256"
) >/dev/null
record_tree dxvk-2.6.2 "$media_dxvk" 'DLL hashes match release-2.6.2.sha256'

stage 'Venus ICD'
mkdir -- "$out/venus-icd"
cp -a -- "$media/rootfs/usr/local/libexec/libvulkan_virtio.so" "$out/venus-icd/"
cp -a -- "$media/rootfs/usr/local/libexec/winetong-venus.json" \
    "$out/venus-icd/virtio_icd.json"
for license in venus-BCn-LICENSE venus-tessellation-LICENSE; do
    if [[ -f $media/rootfs/usr/local/libexec/$license ]]; then
        cp -a -- "$media/rootfs/usr/local/libexec/$license" "$out/venus-icd/"
    fi
done
file -b "$out/venus-icd/libvulkan_virtio.so" | grep -q 'ELF 64-bit.*x86-64' ||
    die 'Venus ICD is not an x86-64 ELF'
python3 -B - "$out/venus-icd/virtio_icd.json" <<'PY'
import json
import sys
from pathlib import Path

metadata = json.loads(Path(sys.argv[1]).read_text())
if Path(metadata['ICD']['library_path']).name != 'libvulkan_virtio.so':
    raise SystemExit('the media ICD is not Venus')
PY
record_tree venus-icd "$media/rootfs/usr/local/libexec" \
    'x86-64 Venus ICD and the rewritten JSON'

stage 'Wine add-ons'
cp -a -- "$addons" "$out/wine-addons"
(
    cd -- "$out/wine-addons"
    sha256sum -c SHA256SUMS
) >/dev/null
record_tree wine-addons "$addons" 'gecko and mono MSIs match the fetch lock'

stage 'Xcursor theme'
cursors="$media/rootfs/usr/share/icons/Adwaita/cursors"
[[ -d $cursors ]] || die "media has no Adwaita cursors: $cursors"
mkdir -- "$out/cursor"
cp -a -- "$cursors" "$out/cursor/cursors"
[[ -n $(find "$out/cursor/cursors" -type f -print -quit) ]] ||
    die 'cursor theme is empty'
record_tree cursor "$cursors" 'Adwaita Xcursor theme'

stage 'session keep-alive'
mkdir -- "$out/keep-alive"
cp -a -- "$media/rootfs/usr/local/libexec/winetong/keep-alive.exe" \
    "$out/keep-alive/keep-alive.exe"
python3 -B - "$out/keep-alive/keep-alive.exe" <<'PY'
import struct
import sys

with open(sys.argv[1], 'rb') as image:
    data = image.read()
assert data[:2] == b'MZ', 'keep-alive has no DOS header'
offset = struct.unpack_from('<I', data, 60)[0]
assert data[offset:offset + 4] == b'PE\0\0', 'keep-alive has no PE header'
machine = struct.unpack_from('<H', data, offset + 4)[0]
assert machine == 0x8664, f'keep-alive machine {machine:#x}, expected 0x8664'
PY
record_tree keep-alive "$media/rootfs/usr/local/libexec/winetong" 'PE32+ x86-64'

stage 'FEXCore root'
cp -a -- "$fex" "$out/fex"
[[ -f $out/fex/libcxx/lib/libc++.a && -f $out/fex/libcxx/lib/libc++abi.a &&
    -f $out/fex/libcxx/lib/libunwind.a ]] ||
    die 'FEX root does not carry the libc++ archives'
record_tree fex "$fex" 'build-x86-fex.sh output'

stage 'math prefix'
mkdir -p -- "$out/math"
cp -a -- "$math" "$out/math/prefix"
[[ -f $out/math/prefix/lib/libsoftfloat_3e.a &&
    -f $out/math/prefix/lib/libcephes_128bit.a ]] ||
    die 'math prefix does not carry the SoftFloat and Cephes archives'
record_tree math/prefix "$math" 'build-x86-math.sh output'

if [[ -n $sysroot ]]; then
    stage 'Venus sysroot'
    cp -a -- "$sysroot" "$out/venus-sysroot"
    [[ -d $out/venus-sysroot/usr/include ]] ||
        die 'Venus sysroot has no usr/include'
    record_tree venus-sysroot "$sysroot" 'Ubuntu amd64 development sysroot'
fi

printf '[winetong-inputs] prepared %s\n' "$out"
