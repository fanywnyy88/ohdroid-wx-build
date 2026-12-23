#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s EXISTING_WINETONG_MEDIA GEN_INIT_CPIO NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

guest=$(cd -- "$(dirname -- "$0")/../guest" && pwd -P)
media=$(realpath -- "$1")
cpio=$(realpath -- "$2")
output=$(realpath -m -- "$3")
(
    cd "$media"
    sha256sum -c SHA256SUMS
)
mkdir -- "$output"
cp -r -- "$media/ramdisk" "$output/ramdisk"
cp -- "$guest/init" "$output/ramdisk/uml-init"
cp -- "$guest/wine-session" "$output/ramdisk/wine-session"
cp -- "$media/packages.tsv" "$output/packages.tsv"
ln -s -- "$media/winetong-ubuntu-amd64.img.gz" "$output/winetong-ubuntu-amd64.img.gz"
(cd "$output/ramdisk" && "$cpio" -t 0 files) | gzip -n > "$output/winetong-initramfs.cpio.gz"
(cd "$output" && sha256sum winetong-initramfs.cpio.gz winetong-ubuntu-amd64.img.gz > SHA256SUMS)
