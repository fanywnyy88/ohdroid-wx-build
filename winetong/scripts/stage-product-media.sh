#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Stages the WineTong product boot media from an existing WineTong media.
#
# Usage (repo root):
#   bash winetong/scripts/stage-product-media.sh EXISTING_WINETONG_MEDIA NEW_OUTPUT_DIR
#
# EXISTING_WINETONG_MEDIA is a verified media directory as built by
# guest/build-rootfs.sh (rootfs/, packages.tsv, SHA256SUMS and the compressed
# root disk). Its rootfs must already carry the session keep-alive at
# /usr/local/libexec/winetong/keep-alive.exe. NEW_OUTPUT_DIR must not exist.
#
# Output in NEW_OUTPUT_DIR: a copy of the input rootfs with the current guest
# init, wine-session, weston.ini, x86-64 control service, x86-64 poweroff
# helper, cursor theme, Wine Gecko and Mono add-on MSIs and optional
# DXVK/Venus payload installed at their final absolute paths, the packed boot
# disk, SHA256SUMS covering only the disk,
# partition-table.json, packages.tsv, and dxvk-release when the DXVK profile is
# enabled. The kernel mounts the disk's first partition directly as root; there
# is no initramfs or /payload layer.
#
# The control service is built by winetong/guest/ctl/build-ctl-service.sh. On
# a non-x86_64 build machine export WINETONG_CTL_CC with a cross driver; the
# default cc works on x86_64 hosts. The staged binary must be a statically
# linked x86-64 ELF because it runs unmodified in the Ubuntu amd64 guest.
# For the GPU build, WINETONG_VENUS_ICD_DIR supplies the version-matched guest libvulkan_virtio.so
# and virtio_icd.json, as verified with the XWayland GPU smoke suite.
# WINETONG_DXVK_RELEASE_DIR opts into the pinned upstream DXVK DLLs.
# WINETONG_DXVK_LICENSE supplies the LICENSE from the matching source tag.
# WINETONG_CURSOR_THEME_DIR points at an Xcursor theme's cursors/ directory.
# WINETONG_WINE_ADDONS_DIR points at a cache prepared by
# guest/fetch-wine-addons.sh. When unset, the pinned MSIs are downloaded into
# the temporary staging directory.
# WINETONG_KEEPALIVE_EXE installs the given PE32+ session keep-alive instead of
# the copy carried by EXISTING_WINETONG_MEDIA; build it with
# guest/build-keep-alive.sh. The input media must still carry one.
#
# Measured on the aarch64 build machine (2026-11-23, stage B): the OHOS NDK
# x86_64-unknown-linux-ohos-clang product passes the x86-64 static assertions
# below but segfaults under the local qemu-x86_64 7.2, so WINETONG_CTL_RUNNER
# cannot validate that product here. Stage B byte-reused the last
# guest-verified winetong_ctl through a WINETONG_CTL_CC wrapper script
# (untracked). That shortcut outlived its wire ABI: the reused v2 binary
# silently entered a v3 product, and every App reply was discarded as a
# version mismatch. Rule: the staged binary must be compiled from the current
# source and carry the WINETONG_CTL_ABI_MARKER asserted below; a checked
# wrapper may choose the compiler, but copying an older binary fails here.
# UML_X11_IME can supply a Linux x86-64 XIM service from the guest
# toolchain. The base must contain libxcb-imdkit1.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s EXISTING_WINETONG_MEDIA NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
guest=$(cd -- "$line_dir/../guest" && pwd -P)
media=$(realpath -- "$1")
output=$(realpath -m -- "$2")
dxvk_manifest="$line_dir/../graphics/dxvk/release-2.6.2.sha256"
dxvk_release=${WINETONG_DXVK_RELEASE_DIR:-}
if [[ -n $dxvk_release ]]; then
    test -n "${WINETONG_VENUS_ICD_DIR:?DXVK requires the Venus ICD}"
    test -f "${WINETONG_DXVK_LICENSE:?Supply the LICENSE from the upstream DXVK 2.6.2 source}"
    if ! LC_ALL=C strings -a "$WINETONG_VENUS_ICD_DIR/libvulkan_virtio.so" |
        grep -Fx 'UML_VENUS_GRAPHICS_COMPAT' >/dev/null; then
        printf 'Rebuild the guest Venus ICD with the graphics compatibility profile\n' >&2
        exit 1
    fi
    dxvk_release=$(realpath -e -- "$dxvk_release")
    (cd "$dxvk_release" && sha256sum -c "$dxvk_manifest")
fi

strip=${WINETONG_WINE_STRIP:-}
[[ -n $strip ]] || {
    printf 'WINETONG_WINE_STRIP is required: pass a PE-capable strip (OHOS NDK llvm-strip)\n' >&2
    exit 2
}
command -v "$strip" >/dev/null || {
    printf 'WINETONG_WINE_STRIP not found: %s\n' "$strip" >&2
    exit 2
}

test -d "$media/rootfs" || {
    printf 'input media has no rootfs directory: %s\n' "$media" >&2
    exit 1
}
# The media contract is one disk archive. Extra initramfs or ramdisk entries
# belong to the retired boot path and must not enter the product media.
if [[ $(grep -c '' "$media/SHA256SUMS") -ne 1 ]] ||
    ! grep -Eqx '[0-9a-f]{64}  winetong-ubuntu-amd64\.img\.gz' "$media/SHA256SUMS"; then
    printf 'input media SHA256SUMS must contain only winetong-ubuntu-amd64.img.gz: %s\n' \
        "$media/SHA256SUMS" >&2
    exit 1
fi
(
    cd "$media"
    sha256sum -c SHA256SUMS
)

# The session keep-alive is part of the media contract since B-2a: wine-session
# anchors the explorer desktop on it. Check it before anything is built or
# created so a stale input media fails without leaving an output directory.
test -f "$media/rootfs/usr/local/libexec/winetong/keep-alive.exe" || {
    printf 'input media rootfs carries no keep-alive.exe; rebuild it with build-rootfs.sh --from and WINETONG_KEEPALIVE_EXE\n' >&2
    exit 1
}
keepalive=${WINETONG_KEEPALIVE_EXE:-}
if [[ -n $keepalive ]]; then
    keepalive=$(realpath -e -- "$keepalive")
    # Same PE32+ check as build-rootfs.sh: a 32-bit or foreign binary would
    # only fail inside the guest, after the media is already packed.
    python3 - "$keepalive" <<'PY'
from pathlib import Path
from struct import unpack
import sys

path = Path(sys.argv[1])
with path.open("rb") as image:
    dos = image.read(64)
    if len(dos) != 64 or dos[:2] != b"MZ":
        sys.exit(f"{path}: missing DOS header")
    image.seek(unpack("<I", dos[60:64])[0])
    header = image.read(26)
    if len(header) != 26 or header[:4] != b"PE\0\0" or (
        unpack("<H", header[4:6])[0], unpack("<H", header[24:26])[0]
    ) != (0x8664, 0x20B):
        sys.exit(f"{path}: unexpected PE machine or optional header")
PY
fi

# Build the control service first so a failed build leaves no output
# directory at all: mkdir rejects an existing path, so an empty dir left
# behind by a failed run would break the retry with the same NEW_OUTPUT_DIR.
# The staging directory is temporary and is removed after the binary has
# been installed into the rootfs tree.
ctl_dir=$(mktemp -d "$output.ctl-build.XXXXXX")
trap 'rm -rf -- "$ctl_dir"' EXIT
bash "$guest/ctl/build-ctl-service.sh" "$ctl_dir"
# /sbin/poweroff is both init's session-end path and the helper the kernel's
# orderly_poweroff() runs after the app's mconsole poweroff request. It must
# be a static x86-64 ELF for the same reason winetong_ctl is.
"${WINETONG_CTL_CC:-cc}" -O2 -s -static -Wall -Wextra -Werror -std=c11 \
    -o "$ctl_dir/winetong-poweroff" "$guest/poweroff.c"
file_out=$(file -b "$ctl_dir/winetong-poweroff")
printf '%s\n' "$file_out"
printf '%s\n' "$file_out" | grep -q 'x86-64' || {
    printf 'poweroff helper is not an x86-64 binary: %s\n' "$file_out" >&2
    exit 1
}
printf '%s\n' "$file_out" | grep -q 'statically linked' || {
    printf 'poweroff helper is not statically linked: %s\n' "$file_out" >&2
    exit 1
}
test -x "$ctl_dir/winetong_ctl"
file_out=$(file -b "$ctl_dir/winetong_ctl")
printf '%s\n' "$file_out"
printf '%s\n' "$file_out" | grep -q 'x86-64' || {
    printf 'not an x86-64 binary: %s\n' "$file_out" >&2
    exit 1
}
printf '%s\n' "$file_out" | grep -q 'statically linked' || {
    printf 'not statically linked: %s\n' "$file_out" >&2
    exit 1
}
# The media must carry a service compiled for the current wire ABI. A stale
# binary reused through a compiler wrapper lacks the marker or carries an
# older one, and the App would discard every reply as an ABI mismatch.
abi=$(awk '$1 == "#define" && $2 == "WINETONG_CTL_ABI_VERSION" {print $3}' \
    "$guest/ctl/wine_ctl.h")
test -n "$abi" || {
    printf 'cannot read WINETONG_CTL_ABI_VERSION from wine_ctl.h\n' >&2
    exit 1
}
LC_ALL=C strings -a "$ctl_dir/winetong_ctl" |
    grep -Fx "winetong_ctl wire-abi=$abi" >/dev/null || {
    printf 'winetong_ctl lacks wire ABI %s; refusing a stale service binary\n' "$abi" >&2
    exit 1
}
printf 'winetong_ctl wire ABI %s marker verified\n' "$abi"

# Wine add-ons: the guest's appwiz.cpl requests these exact MSI names under
# /usr/share/wine/{gecko,mono}/ and installs them into the prefix on first
# use. Staging them keeps .NET and embedded-HTML programs working offline and
# skips the Wine Gecko Installer download dialog.
addons_dir=${WINETONG_WINE_ADDONS_DIR:-}
if [[ -n $addons_dir ]]; then
    addons_dir=$(realpath -e -- "$addons_dir")
else
    addons_dir="$ctl_dir/wine-addons"
fi
bash "$guest/fetch-wine-addons.sh" "$addons_dir"

mkdir -- "$output"
rootfs="$output/rootfs"
# The input rootfs is root-owned (UIDs come from the Ubuntu tarball). Copy it
# without touching the input and keep using install/rm under sudo for writes.
sudo -n cp -a --reflink=auto "$media/rootfs" "$rootfs"
bash "$line_dir/../../graphics/guest/x11-ime/stage.sh" "$rootfs" x86-64

sudo -n install -D -m 0755 "$guest/init" "$rootfs/usr/local/sbin/uml-init"
sudo -n install -D -m 0755 "$guest/wine-session" "$rootfs/usr/local/libexec/winetong-session"
sudo -n install -D -m 0644 "$guest/weston.ini" "$rootfs/etc/winetong/weston.ini"
if [[ -n $keepalive ]]; then
    sudo -n install -m 0755 "$keepalive" "$rootfs/usr/local/libexec/winetong/keep-alive.exe"
else
    sudo -n install -m 0755 "$media/rootfs/usr/local/libexec/winetong/keep-alive.exe" \
        "$rootfs/usr/local/libexec/winetong/keep-alive.exe"
fi
# Wine add-ons are data payloads, not package files; the trim below only
# removes files owned by unreachable packages and must leave them in place.
for msi in gecko/wine-gecko-2.47.4-x86.msi gecko/wine-gecko-2.47.4-x86_64.msi \
    mono/wine-mono-10.4.1-x86.msi; do
    sudo -n install -D -m 0644 "$addons_dir/$msi" "$rootfs/usr/share/wine/$msi"
done
sudo -n install -m 0755 -- "$ctl_dir/winetong_ctl" "$rootfs/usr/local/libexec/winetong_ctl"
sudo -n install -m 0755 -- "$ctl_dir/winetong-poweroff" "$rootfs/usr/sbin/poweroff"
# The retired Windows task helper must not survive from an incremental base.
sudo -n rm -f -- "$rootfs/usr/local/libexec/winetong-task.exe"

# The guest rootfs ships no Xcursor theme, so XWayland and Wine fall back to
# the tiny core-font cursor regardless of XCURSOR_SIZE. Stage the common
# cursors of an Xcursor theme (WINETONG_CURSOR_THEME_DIR points at its
# cursors/ directory) under /usr/share/icons. init exports XCURSOR_THEME=Adwaita
# and the DPI-derived XCURSOR_SIZE to every child.
if [[ -n ${WINETONG_CURSOR_THEME_DIR:-} ]]; then
    cursor_theme=$(realpath -e -- "$WINETONG_CURSOR_THEME_DIR") || {
        printf 'cursor theme directory not found: %s\n' "$WINETONG_CURSOR_THEME_DIR" >&2
        exit 1
    }
    sudo -n rm -rf -- "$rootfs/usr/share/icons/Adwaita/cursors" \
        "$rootfs/usr/share/icons/default"
    sudo -n install -d -m 0755 -- "$rootfs/usr/share/icons/Adwaita/cursors" \
        "$rootfs/usr/share/icons/default"
    printf '[Icon Theme]\nInherits=Adwaita\n' > "$ctl_dir/index.theme"
    sudo -n install -m 0644 "$ctl_dir/index.theme" \
        "$rootfs/usr/share/icons/default/index.theme"
    for name in left_ptr xterm hand2 crosshair fleur question_arrow \
        sb_h_double_arrow sb_v_double_arrow sb_left_arrow sb_right_arrow \
        sb_up_arrow sb_down_arrow size_fdiag size_bdiag size_hor size_ver \
        top_left_corner top_right_corner bottom_left_corner bottom_right_corner \
        left_side right_side top_side bottom_side watch left_ptr_watch; do
        [[ -f $cursor_theme/$name ]] || continue
        sudo -n install -m 0644 -- "$cursor_theme/$name" \
            "$rootfs/usr/share/icons/Adwaita/cursors/$name"
    done
else
    printf 'warning: WINETONG_CURSOR_THEME_DIR unset; the guest keeps the core-font cursor\n' >&2
fi

if [[ -n ${WINETONG_VENUS_ICD_DIR:-} ]]; then
    file -b "$WINETONG_VENUS_ICD_DIR/libvulkan_virtio.so" | grep -q 'ELF 64-bit.*x86-64'
    sudo -n install -m 0644 -- "$WINETONG_VENUS_ICD_DIR/libvulkan_virtio.so" \
        "$rootfs/usr/local/libexec/libvulkan_virtio.so"
    python3 - "$WINETONG_VENUS_ICD_DIR/virtio_icd.json" "$ctl_dir/winetong-venus.json" <<'PY'
import json
from pathlib import Path
import sys

metadata = json.loads(Path(sys.argv[1]).read_text())
if Path(metadata['ICD']['library_path']).name != 'libvulkan_virtio.so':
    raise SystemExit('The supplied Vulkan ICD is not Venus')
metadata['ICD']['library_path'] = '/usr/local/libexec/libvulkan_virtio.so'
Path(sys.argv[2]).write_text(json.dumps(metadata) + '\n')
PY
    sudo -n install -m 0644 -- "$ctl_dir/winetong-venus.json" \
        "$rootfs/usr/local/libexec/winetong-venus.json"
    sudo -n sed -i 's/^renderer=pixman$/renderer=gl/' "$rootfs/etc/winetong/weston.ini"
    grep -Fxq 'renderer=gl' "$rootfs/etc/winetong/weston.ini"
    if [[ -f $WINETONG_VENUS_ICD_DIR/LICENSE.bcn-shaders ]]; then
        sudo -n install -m 0644 "$WINETONG_VENUS_ICD_DIR/LICENSE.bcn-shaders" \
            "$rootfs/usr/local/libexec/venus-BCn-LICENSE"
    fi
    if [[ -f $WINETONG_VENUS_ICD_DIR/LICENSE.tessellation-domain ]]; then
        sudo -n install -m 0644 "$WINETONG_VENUS_ICD_DIR/LICENSE.tessellation-domain" \
            "$rootfs/usr/local/libexec/venus-tessellation-LICENSE"
    fi
fi

# DXVK is reinstalled from scratch so restaging without the release option
# cannot leave enabled DLLs behind in the disk tree.
dxvk_root="$rootfs/usr/local/libexec/winetong-dxvk"
sudo -n rm -rf -- "$dxvk_root"
sudo -n rm -f -- "$rootfs/usr/local/libexec/winetong-dxvk-prefix"
rm -f -- "$output/dxvk-release"
sudo -n install -m 0755 "$guest/dxvk-prefix" \
    "$rootfs/usr/local/libexec/winetong-dxvk-prefix"
sudo -n install -D -m 0644 "$dxvk_manifest" "$dxvk_root/release-2.6.2.sha256"
printf '0\n' > "$ctl_dir/dxvk-enabled"
if [[ -n $dxvk_release ]]; then
    printf '1\n' > "$ctl_dir/dxvk-enabled"
    printf '2.6.2\n' > "$output/dxvk-release"
    sudo -n install -m 0644 "$WINETONG_DXVK_LICENSE" "$dxvk_root/LICENSE"
    while read -r _ dll; do
        sudo -n install -D -m 0644 "$dxvk_release/$dll" "$dxvk_root/$dll"
    done < "$dxvk_manifest"
fi
sudo -n install -m 0644 "$ctl_dir/dxvk-enabled" "$dxvk_root/enabled"

# Older base media can still carry the retired startup probe.
sudo -n rm -rf -- "$rootfs/usr/local/libexec/winetong-exec-probe"

cp -- "$media/packages.tsv" "$output/packages.tsv"
printf '[stage-product-media] trimming the product rootfs\n'
sudo -n env WINETONG_WINE_STRIP="$strip" \
    WINETONG_WINE_READELF="${WINETONG_WINE_READELF:-}" \
    PATH="$PATH" \
    bash "$guest/trim-product-rootfs.sh" "$rootfs"
# The add-ons must survive the trim with the bytes Wine 11.0 expects; a
# truncated or substituted MSI would silently fall back to the download
# dialog at runtime.
(
    cd "$rootfs/usr/share/wine"
    sha256sum -c "$addons_dir/SHA256SUMS"
)
bash "$line_dir/pack-rootfs.sh" "$rootfs" "$output"
