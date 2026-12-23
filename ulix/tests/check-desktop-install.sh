#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Acceptance check for a built Ulix disk image.
#
# Usage:
#   bash ulix/tests/check-desktop-install.sh ULIX_DISK_IMG NEW_WORK_DIR
#
# Mounts the root filesystem read-only and checks the Debian release, desktop
# packages and boot wiring in a chroot. The ulix-desktop service is enabled, the serial getty is
# masked, and the autostart entry that reports the desktop to the host is
# installed. Exports the resolved package versions.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s ULIX_DISK_IMG NEW_WORK_DIR\n' "$0" >&2
    exit 2
fi
disk=$(realpath -e -- "$1")
ulix=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
size_mib=$(cat "$ulix/guest/disk-size-mib")
mkdir -- "$2"
work=$(realpath -- "$2")
root=$work/rootfs
priv=()
if (( EUID != 0 )); then
    priv=(sudo -n)
fi
sectors=$(sfdisk --json "$disk" | python3 -c '
import json, sys
table = json.load(sys.stdin)["partitiontable"]
partition, = table["partitions"]
assert table["label"] == "gpt" and table["sectorsize"] == 512 and partition["start"] == 2048
print(partition["size"])
')
test "$(stat -c %s "$disk")" -eq "$((size_mib << 20))"
mkdir "$root"
loop=$("${priv[@]}" losetup --read-only --find --show --offset 1048576 \
    --sizelimit "$((sectors * 512))" "$disk")
trap 'if mountpoint -q "$root"; then "${priv[@]}" umount "$root"; fi; "${priv[@]}" losetup -d "$loop"' EXIT
"${priv[@]}" mount -o ro,noload -t ext4 "$loop" "$root"

"${priv[@]}" unshare --mount --propagation private --pid --fork sh -eu -c '
    root=$1
    systemctl --root="$root" is-enabled ulix-desktop.service \
        systemd-networkd.service systemd-resolved.service
    mount -t tmpfs tmpfs "$root/dev"
    mknod -m 666 "$root/dev/null" c 1 3
    mkdir -p "$root/dev/pts"
    mount -t devpts devpts "$root/dev/pts"
    mount -t tmpfs -o mode=1777 tmpfs "$root/tmp"
    mount -t proc proc "$root/proc"
    chroot "$root" /bin/sh -ec "
        grep -qx ID=debian /etc/os-release
        grep -qx VERSION_CODENAME=trixie /etc/os-release
        test -f /usr/share/keyrings/debian-archive-keyring.gpg
        test -z \"\$(dpkg --audit)\"
        test \"\$(id -u user)\" = 1000
        locale -a | grep -Fx zh_CN.utf8
        grep -q /home/user/Download /etc/fstab
        test \"\$(runuser -u user -- xdg-user-dir DOWNLOAD)\" = /home/user/Download
        test -d /mnt/shared
        test \"\$(readlink /mnt/shared/Download)\" = /home/user/Download
        test \"\$(readlink /etc/resolv.conf)\" = /run/systemd/resolve/stub-resolv.conf
        test -x /sbin/init
        test -x /usr/lib/systemd/systemd-growfs
        test -f /usr/lib/systemd/system/systemd-growfs-root.service
        command -v Xorg
        command -v startx
        command -v dbus-run-session
        command -v xfce4-session
        command -v xwininfo
        command -v xfce4-panel
        command -v xfdesktop
        command -v xfce4-terminal
        test -e /usr/lib/aarch64-linux-gnu/dri/virtio_gpu_dri.so
        ls /usr/share/vulkan/icd.d/virtio_icd*.json
        test -r /usr/share/locale/zh_CN/LC_MESSAGES/xfce4-panel.mo
        test ! -e /usr/local/sbin/ulix-install-desktop
        test ! -e /usr/sbin/policy-rc.d
        test -x /usr/local/sbin/ulix-desktop
        test -x /usr/local/sbin/ulix-session
        test -x /usr/local/libexec/uml-x11-ime
        test -r /usr/local/libexec/uml-x11-ime-start
        test -x /usr/local/sbin/ulix-desktop-ready
        test -f /etc/xdg/autostart/ulix-desktop-ready.desktop
        # The Xfce menu takes every category icon from the session icon theme
        # and falls back to the symbolic variant of a name. Adwaita 48 keeps
        # its full-colour icons in AdwaitaLegacy; an image without that theme
        # shows categories such as Settings and Accessories without icons.
        for directory in /usr/share/desktop-directories/*.directory; do
            icon=\$(sed -n \"s/^Icon=//p\" \"\$directory\" | head -n 1)
            [ -n \"\$icon\" ] || continue
            case \"\$icon\" in
                *.png | *.svg) find /usr/share/icons -name \"\$icon\" | grep -q . ;;
                *) find /usr/share/icons \( -name \"\$icon.png\" -o -name \"\$icon.svg\" \\
                        -o -name \"\$icon-symbolic.svg\" \) | grep -q . ;;
            esac || { echo \"menu category icon missing: \$icon\"; exit 1; }
        done
        test -f /etc/systemd/system/ulix-desktop.service
        test -L /etc/systemd/system/graphical.target.wants/ulix-desktop.service
        test \"\$(readlink /etc/systemd/system/default.target)\" = /usr/lib/systemd/system/graphical.target
        test \"\$(readlink /etc/systemd/system/serial-getty@hvc0.service)\" = /dev/null
        test ! -e /etc/systemd/system/serial-getty@hvc0.service.d
    "
    chroot "$root" systemd-analyze --man=no verify /etc/systemd/system/ulix-desktop.service \
        /usr/lib/systemd/system/systemd-growfs-root.service
' _ "$root"
"${priv[@]}" chroot "$root" /usr/bin/dpkg-query -W -f='${Package}\t${Version}\n' | LC_ALL=C sort > "$work/resolved-packages.tsv"
"${priv[@]}" df -h "$root"
printf 'ULIX_XFCE_CHECK=pass\n'
