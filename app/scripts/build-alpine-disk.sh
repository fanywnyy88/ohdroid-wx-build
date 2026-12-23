#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the UML Minimal Alpine terminal disk.
#
# Usage:
#   bash app/scripts/build-alpine-disk.sh NEW_OUTPUT_DIR ALPINE_MINIROOTFS
#
# NEW_OUTPUT_DIR       Receives uml-alpine.img, uml-alpine.img.gz and the
#                      input/package records; must not exist
# ALPINE_MINIROOTFS    alpine-minirootfs-3.24.4-aarch64.tar.gz
#
# The disk is a 256 MiB GPT/ext4 image with the Alpine minirootfs and
# app/guest/alpine/alpine-init installed as /usr/local/sbin/uml-init.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s NEW_OUTPUT_DIR ALPINE_MINIROOTFS\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
assets="$root/app/guest/alpine"
source "$root/tools/rootfs/guest-disk.sh"

base=$(realpath -- "$2")
profile=uml-alpine
begin_guest_disk "$profile" "$1"

size_mib=256
disk_id=6d1f8f0e-3f4b-4d1e-9f4a-2b7c5e8a1d20
part_id=0c9a7b64-2e51-4a8f-b3d6-7f1e9c4a2b58
fs_id=4e2d9a1c-8b3f-4c7a-a5d1-6f0e2c9b7a43

install_alpine_rootfs "$base" "$assets/alpine-arm64.sha256"
"${root_cmd[@]}" install -D -m 0755 "$assets/alpine-init" "$rootfs/usr/local/sbin/uml-init"
record_alpine_disk_inputs "$base"
write_guest_disk "$profile" "$size_mib" "$disk_id" "$part_id" "$fs_id"
printf 'built %s/uml-alpine.img.gz\n' "$(realpath -- "$1")"
