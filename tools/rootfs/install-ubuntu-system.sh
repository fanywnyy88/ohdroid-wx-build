#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s ROOTFS DEB_CACHE\n' "$0" >&2
    exit 2
fi

source_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
rootfs=$(realpath -- "$1")
mkdir -p -- "$2"
cache=$(realpath -- "$2")
root_cmd=()
if (( EUID != 0 )); then
    root_cmd=(sudo -n)
fi
download=$(mktemp -d "$cache/.download.XXXXXX")
trap 'rm -rf -- "$download"' EXIT

packages="$rootfs/tmp/uml-build-debs"
"${root_cmd[@]}" install -d -m 0755 "$packages"
while IFS=$'\t' read -r digest name uri; do
    [[ $digest == \#* || -z $digest ]] && continue
    file="$cache/$name"
    if [[ ! -f $file ]]; then
        curl --fail --location --retry 2 --output "$download/$name" "$uri"
        printf '%s  %s\n' "$digest" "$download/$name" | sha256sum --check --status -
        mv -f -- "$download/$name" "$file"
    fi
    printf '%s  %s\n' "$digest" "$file" | sha256sum --check -
    "${root_cmd[@]}" install -m 0644 "$file" "$packages/$name"
done < "$source_dir/ubuntu-system-debs.tsv"

printf '#!/bin/sh\nexit 101\n' | "${root_cmd[@]}" tee "$rootfs/usr/sbin/policy-rc.d" >/dev/null
"${root_cmd[@]}" chmod 0755 "$rootfs/usr/sbin/policy-rc.d"
"${root_cmd[@]}" unshare --mount --propagation private --net --pid --fork sh -s -- "$rootfs" <<'SH'
set -eu
rootfs=$1
mount -t proc proc "$rootfs/proc"
mount -t tmpfs -o mode=0755 tmpfs "$rootfs/dev"
mknod -m 0666 "$rootfs/dev/null" c 1 3
mknod -m 0666 "$rootfs/dev/zero" c 1 5
mknod -m 0666 "$rootfs/dev/random" c 1 8
mknod -m 0666 "$rootfs/dev/urandom" c 1 9
ln -s /proc/self/fd "$rootfs/dev/fd"
DEBIAN_FRONTEND=noninteractive SYSTEMD_OFFLINE=1 chroot "$rootfs" /bin/sh -ec '
    apt-get -o Dpkg::Use-Pty=0 --no-install-recommends -y install /tmp/uml-build-debs/*.deb
    test -z "$(dpkg --audit)"
    test -x /sbin/init
'
SH
"${root_cmd[@]}" rm -rf -- "$packages" "$rootfs/usr/sbin/policy-rc.d"
"${root_cmd[@]}" truncate -s 0 "$rootfs/etc/machine-id"
printf 'ulix\n' | "${root_cmd[@]}" tee "$rootfs/etc/hostname" >/dev/null
"${root_cmd[@]}" ln -sfn /usr/lib/systemd/system/multi-user.target "$rootfs/etc/systemd/system/default.target"
"${root_cmd[@]}" install -d -m 0755 "$rootfs/etc/systemd/system/getty.target.wants"
"${root_cmd[@]}" ln -sfn /usr/lib/systemd/system/serial-getty@.service \
    "$rootfs/etc/systemd/system/getty.target.wants/serial-getty@hvc0.service"
"${root_cmd[@]}" install -D -m 0644 "$source_dir/ubuntu-system-getty.conf" \
    "$rootfs/etc/systemd/system/serial-getty@hvc0.service.d/uml.conf"
"${root_cmd[@]}" install -D -m 0644 "$source_dir/ubuntu-system-console.sh" \
    "$rootfs/etc/profile.d/uml-system-console.sh"
