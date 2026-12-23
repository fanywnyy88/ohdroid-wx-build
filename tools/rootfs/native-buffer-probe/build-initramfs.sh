#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s LINUX_CHECKOUT BUSYBOX_ARM64_DEB NEW_MEDIA_DIRECTORY\n' "$0" >&2
    exit 2
fi

test "$(uname -m)" = aarch64
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
repo=$(cd "$here/../../.." && pwd -P)
linux=$(realpath "$1")
busybox=$(realpath "$2")
printf 'c833be48abfa16bc19c4966ec93e289ff1ce5d2f1476cad3a57bd105378cd15c  %s\n' "$busybox" | sha256sum -c
mkdir -- "$3"
out=$(realpath "$3")
root="$out/root"
mkdir -p "$root"/{bin,dev,proc,sys}
ar p "$busybox" data.tar.xz | tar -xJOf - ./usr/bin/busybox >"$root/bin/busybox"
chmod 755 "$root/bin/busybox"
ln -s busybox "$root/bin/sh"

mkdir -p "$out/headers" "$out/scripts"
cc -O2 "$linux/scripts/unifdef.c" -o "$out/scripts/unifdef"
(
    cd "$out"
    for name in drm drm_mode drm_fourcc virtgpu_drm; do
        sh "$linux/scripts/headers_install.sh" "$linux/include/uapi/drm/$name.h" "$out/headers/$name.h"
    done
)
cc -std=c11 -static -O2 -Wall -Wextra -Werror -Wl,-z,max-page-size=4096 \
    -I"$out/headers" -I"$repo/runtime/display/tests/host-gpu" \
    "$here/guest.c" -o "$root/bin/native-buffer-guest"

cat >"$root/init" <<'INIT'
#!/bin/sh
set -e
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
/bin/native-buffer-guest || echo "UML_NATIVE_BUFFER_GUEST_EXIT=$?"
while :; do /bin/busybox sleep 60; done
INIT
chmod 755 "$root/init"

(cd "$root" && find . -print0 | sort -z | cpio --null --quiet -o -H newc --reproducible --owner 0:0) \
    | gzip -n -c >"$out/initramfs.cpio.gz"
head -c $((512 * 1024 * 1024)) /dev/zero | gzip -n -1 -c >"$out/unused-disk.img.gz"
