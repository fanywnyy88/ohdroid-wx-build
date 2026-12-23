#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the Wayland/Venus probe media as a disk for the Ulix disk-direct path.
#
# Usage:
#   bash tools/rootfs/wayland-probe/build-disk.sh \
#       [--gl|--vulkan|--mixed|--mixed-720p|--mixed-soak|--wsi-lifecycle|--wsi-recovery VIRGL_SOURCE|--prime-readers VIRGL_SOURCE] \
#       BUSYBOX_ARM64_DEB NEW_DISK_DIR
#
# NEW_DISK_DIR must not exist. The output is
# NEW_DISK_DIR/disk/wayland-probe.img.gz, a GPT/ext4 image of exactly 1536 MiB
# with the probe init at /sbin/init. The diagnostic Ulix session reserves that size and
# boots the first partition with root=/dev/ubda1 rootfstype=ext4
# init=/sbin/init.
#
# The payload comes from build-media.sh, so the same pinned Debian manifest,
# Weston configuration and Vulkan/GL clients are used. The initramfs that
# build-media.sh also writes stays in NEW_DISK_DIR/media and is not part of the
# disk.
set -euo pipefail

mode=gles
extent=640x480
soak_frames=0
virgl_source=
case ${1:-} in
    --gl|--vulkan|--mixed) mode=${1#--}; shift ;;
    --mixed-720p) mode=mixed; extent=1280x720; shift ;;
    --mixed-soak) mode=mixed; extent=1280x720; soak_frames=18000; shift ;;
    --wsi-lifecycle) mode=wsi-lifecycle; shift ;;
    --prime-readers|--wsi-recovery)
        mode=${1#--}
        virgl_source=${2:?requires a virglrenderer source tree}
        shift 2 ;;
esac
if (( $# != 2 )); then
    printf 'usage: %s [--gl|--vulkan|--mixed|--mixed-720p|--mixed-soak|--wsi-lifecycle|--wsi-recovery VIRGL_SOURCE|--prime-readers VIRGL_SOURCE] BUSYBOX_ARM64_DEB NEW_DISK_DIR\n' "$0" >&2
    exit 2
fi
test "$(uname -m)" = aarch64

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
busybox=$(realpath -- "$1")
out=$(realpath -m -- "$2")
[[ ! -e $out ]] || { printf 'output directory already exists: %s\n' "$out" >&2; exit 1; }

media_args=(--gl)
case $mode in
    vulkan) media_args=(--vulkan) ;;
    wsi-lifecycle) media_args=(--wsi-lifecycle) ;;
    prime-readers|wsi-recovery) media_args=("--$mode" "$virgl_source") ;;
    mixed)
        if (( soak_frames )); then
            media_args=(--mixed-soak)
        elif [[ $extent == 1280x720 ]]; then
            media_args=(--mixed-720p)
        else
            media_args=(--mixed)
        fi
        ;;
esac

mkdir -- "$out"
media="$out/media"
bash "$here/build-media.sh" "${media_args[@]}" "$busybox" "$media"

source "$here/../guest-disk.sh"
profile=wayland-probe
begin_guest_disk "$profile" "$out/disk"
"${root_cmd[@]}" cp -a "$media/root/." "$rootfs/"
"${root_cmd[@]}" install -D -m 0755 "$media/root/init" "$rootfs/sbin/init"

size_mib=1536
disk_id=8d3f2a61-4c7b-4e19-9a05-6b2c8d7e1f43
part_id=1f7c9d52-3a68-4b0e-8d47-2c5e9a6f0b81
fs_id=5a2e7c94-6d13-4f8b-b07e-3c9d1a4e8f26
write_guest_disk "$profile" "$size_mib" "$disk_id" "$part_id" "$fs_id"
printf 'built %s/%s.img.gz\n' "$(realpath -- "$out/disk")" "$profile"
