#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Refresh the guest init and wine-session in a copy of a verified product
# media and repack the disk. Use this when only those two files change and the
# Wine, DXVK, Venus and ctl payloads stay as they are.
#
# Usage (repository root):
#   bash winetong/scripts/refresh-media-init.sh EXISTING_MEDIA NEW_OUTPUT_DIR
#
# EXISTING_MEDIA   Verified product media directory (rootfs/, packages.tsv,
#                  dxvk-release, winetong-ubuntu-amd64.img.gz)
# NEW_OUTPUT_DIR   Must not exist; receives the refreshed rootfs, the packed
#                  disk, SHA256SUMS, partition-table.json, packages.tsv and
#                  dxvk-release
#
# The control service and the Wine payload are not rebuilt. A full payload
# change still goes through stage-product-media.sh.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s EXISTING_MEDIA NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
guest="$root/winetong/guest"
media=$(realpath -e -- "$1")
output=$(realpath -m -- "$2")
[[ -d $media/rootfs ]] || { printf 'input media has no rootfs: %s\n' "$media" >&2; exit 1; }
[[ ! -e $output ]] || { printf 'output directory already exists: %s\n' "$output" >&2; exit 1; }
for required in \
    usr/local/sbin/uml-init \
    usr/local/libexec/winetong-session \
    usr/local/libexec/winetong/keep-alive.exe; do
    [[ -f $media/rootfs/$required ]] || {
        printf 'input media is missing %s\n' "$required" >&2
        exit 1
    }
done

mkdir -- "$output"
sudo -n cp -a "$media/rootfs" "$output/rootfs" ||
    { printf 'cannot copy the media rootfs\n' >&2; exit 1; }
sudo -n install -D -m 0755 "$guest/init" "$output/rootfs/usr/local/sbin/uml-init"
sudo -n install -D -m 0755 "$guest/wine-session" \
    "$output/rootfs/usr/local/libexec/winetong-session"
cp -- "$media/packages.tsv" "$output/packages.tsv"
if [[ -f $media/dxvk-release ]]; then
    cp -- "$media/dxvk-release" "$output/dxvk-release"
fi
bash "$root/winetong/scripts/pack-rootfs.sh" "$output/rootfs" "$output"
printf '[winetong-media] refreshed %s\n' "$output"
