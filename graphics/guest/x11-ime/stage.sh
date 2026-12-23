#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Install the bridge into a guest tree. Build on the target distro or select
# an explicitly cross-built binary with UML_X11_IME.
set -euo pipefail
if (( $# != 2 )); then
    printf 'usage: %s ROOTFS aarch64|x86-64\n' "$0" >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
rootfs=$1
architecture=$2
case $architecture in
    aarch64)
        triplet=aarch64-linux-gnu
        machine=AArch64
        ;;
    x86-64)
        triplet=x86_64-linux-gnu
        machine='Advanced Micro Devices X86-64'
        ;;
    *) exit 2 ;;
esac
for lib in libxcb.so.1 libxcb-util.so.1 libxcb-imdkit.so.1; do
    if [[ ! -e $rootfs/usr/lib/$triplet/$lib ]]; then
        printf 'XIM guest library missing: %s (%s)\n' "$lib" "$triplet" >&2
        exit 1
    fi
done
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
binary=${UML_X11_IME:-$work/uml-x11-ime}
if [[ -z ${UML_X11_IME:-} ]]; then
    bash "$here/build.sh" "$binary"
fi
readelf -h "$binary" | awk -F: -v machine="$machine" '
    $1 ~ /Machine/ { sub(/^[[:space:]]+/, "", $2); found = ($2 == machine) }
    END { exit !found }
' || {
    printf 'Wrong XIM guest architecture: expected %s in %s\n' "$machine" "$binary" >&2
    exit 1
}
sudo -n install -D -m 0755 "$binary" "$rootfs/usr/local/libexec/uml-x11-ime"
sudo -n install -D -m 0644 "$here/start.sh" "$rootfs/usr/local/libexec/uml-x11-ime-start"
