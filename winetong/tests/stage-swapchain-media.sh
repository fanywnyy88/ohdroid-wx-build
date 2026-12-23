#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Usage: stage-swapchain-media.sh PRODUCT_MEDIA NEW_MEDIA_DIR MINGW_BIN
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s PRODUCT_MEDIA NEW_MEDIA_DIR MINGW_BIN\n' "$0" >&2
    exit 2
fi
tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$tests/../.." && pwd -P)
media=$(realpath -e -- "$1")
output=$(realpath -m -- "$2")
mingw=$(realpath -e -- "$3")
[[ $(cat "$media/dxvk-release") == 2.6.2 ]]
[[ $(cat "$media/rootfs/usr/local/libexec/winetong-probe/enabled") == 0 ]]

mkdir -- "$output"
work=$(mktemp -d "${TMPDIR:-/tmp}/wt-swapchain-media.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
for arch in i686 x86_64; do
    case $arch in
        i686) bits=32 ;;
        x86_64) bits=64 ;;
    esac
    "$mingw/$arch-w64-mingw32-clang" -O2 -s -std=c11 -Wall -Wextra -Werror \
        "$tests/d3d-swapchain-probe.c" -o "$work/swapchain$bits.exe" -ld3d9 -ld3d11 -luuid -luser32
done

# Keep the input media untouched. Replace the session entry by rename so it
# no longer shares an inode with the product media.
sudo -n cp -al -- "$media/rootfs" "$output/rootfs"
libexec="$output/rootfs/usr/local/libexec"
sudo -n install -d -m 0755 -- "$libexec/winetong-swapchain"
sudo -n install -m 0644 -- "$work/swapchain32.exe" "$work/swapchain64.exe" "$libexec/winetong-swapchain/"
sudo -n install -m 0755 -- "$tests/swapchain-session.sh" "$libexec/winetong-swapchain/run"
grep -Fx 'diagnostics=/run/winetong-diagnostics.sh' "$libexec/winetong-session" >/dev/null
sed 's@^diagnostics=/run/winetong-diagnostics\.sh$@diagnostics=/usr/local/libexec/winetong-swapchain/run@' \
    "$libexec/winetong-session" >"$work/winetong-session"
sudo -n install -m 0755 -- "$work/winetong-session" "$libexec/winetong-session.swapchain"
sudo -n mv -T -- "$libexec/winetong-session.swapchain" "$libexec/winetong-session"

(cd -- "$libexec/winetong-dxvk" && sha256sum -c "$root/winetong/graphics/dxvk/release-2.6.2.sha256")
cp -- "$media/packages.tsv" "$media/dxvk-release" "$output/"
bash "$root/winetong/scripts/pack-rootfs.sh" "$output/rootfs" "$work"
mv -- "$work/winetong-ubuntu-amd64.img.gz" "$work/SHA256SUMS" "$work/partition-table.json" "$output/"
