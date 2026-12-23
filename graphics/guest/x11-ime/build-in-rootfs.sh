#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the XIM bridge inside a Debian guest rootfs.
#
# Usage:
#   bash graphics/guest/x11-ime/build-in-rootfs.sh ROOTFS OUTPUT
#
# ROOTFS  Debian tree whose architecture matches the build host
# OUTPUT  Host path that receives the aarch64/x86-64 binary
#
# The rootfs temporarily installs the compiler and xcb development packages,
# builds server.c with its own toolchain and libraries, then removes those
# packages. The image therefore carries only the runtime libraries, and the
# build does not depend on the host distribution's development packages.
# Use UML_X11_IME to supply a cross-built binary instead.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s ROOTFS OUTPUT\n' "$0" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
rootfs=$(realpath -- "$1")
output=$(realpath -m -- "$2")
root_cmd=()
if (( EUID != 0 )); then
    root_cmd=(sudo -n)
fi

root_arch=$("${root_cmd[@]}" chroot "$rootfs" dpkg --print-architecture)
host_arch=$(uname -m)
case "$root_arch:$host_arch" in
    arm64:aarch64|amd64:x86_64) ;;
    *)
        printf 'Cannot run a %s rootfs compiler on %s; set UML_X11_IME\n' \
            "$root_arch" "$host_arch" >&2
        exit 1
        ;;
esac

packages=(gcc libc6-dev pkg-config libxcb1-dev libxcb-imdkit-dev)
"${root_cmd[@]}" chroot "$rootfs" env DEBIAN_FRONTEND=noninteractive \
    apt-get update
"${root_cmd[@]}" chroot "$rootfs" env DEBIAN_FRONTEND=noninteractive \
    apt-get -y --no-install-recommends install "${packages[@]}"

source_dir=$(mktemp -d)
trap 'rm -rf -- "$source_dir"' EXIT
cp -- "$here/server.c" "$source_dir/"
cp -a -- "$here/../../../runtime/frontend" "$source_dir/runtime-frontend"

"${root_cmd[@]}" rm -rf "$rootfs/tmp/uml-x11-ime-src" "$rootfs/tmp/uml-x11-ime"
"${root_cmd[@]}" cp -a -- "$source_dir" "$rootfs/tmp/uml-x11-ime-src"
"${root_cmd[@]}" chroot "$rootfs" /bin/sh -ec '
    cd /tmp/uml-x11-ime-src
    cc -std=c11 -O2 -Wall -Wextra -Werror \
        $(pkg-config --cflags xcb-imdkit xcb) -I runtime-frontend \
        server.c $(pkg-config --libs xcb-imdkit xcb) -o /tmp/uml-x11-ime
'
mkdir -p -- "$(dirname -- "$output")"
"${root_cmd[@]}" cat "$rootfs/tmp/uml-x11-ime" > "$output"

# Leave the guest with runtime libraries only: the compiler and development
# packages are build-time inputs, not image contents.
"${root_cmd[@]}" rm -rf "$rootfs/tmp/uml-x11-ime-src" "$rootfs/tmp/uml-x11-ime"
"${root_cmd[@]}" chroot "$rootfs" env DEBIAN_FRONTEND=noninteractive \
    apt-get -y purge --auto-remove "${packages[@]}"
"${root_cmd[@]}" chroot "$rootfs" apt-get clean
"${root_cmd[@]}" rm -rf "$rootfs"/var/lib/apt/lists/*
