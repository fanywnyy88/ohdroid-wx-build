#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the Ulix Debian arm64 desktop seed from signed Debian snapshots.
# Usage: bash ulix/scripts/build-guest-disk.sh NEW_OUTPUT_DIR
# UML_X11_IME can supply a cross-built Linux aarch64 XIM service.
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi
if [[ $(uname -m) != aarch64 ]]; then
    printf 'Ulix needs an arm64 Linux build host for the Debian chroot\n' >&2
    exit 1
fi

ulix=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
assets="$ulix/guest"
source "$ulix/../tools/rootfs/guest-disk.sh"

bootstrap_debian() {
    local bootstrap="$work/bootstrap" mirror
    local tool=debootstrap_1.0.141_all.deb
    local keyring=debian-archive-keyring_2025.1_all.deb
    mkdir -- "$bootstrap"
    (
        cd -- "$bootstrap"
        curl -fLsS --retry 2 -O "https://deb.debian.org/debian/pool/main/d/debootstrap/$tool"
        curl -fLsS --retry 2 -O "https://deb.debian.org/debian/pool/main/d/debian-archive-keyring/$keyring"
        cat <<'SHA' | sha256sum --check -
8c02cb8ad712eb67afb0d23fab175c562804cc97eda70b70cb0f3bc2a21732d7  debootstrap_1.0.141_all.deb
9ea7778e443144ca490668737a8ab22dd3e748bb99e805e22ec055abeb3c7fac  debian-archive-keyring_2025.1_all.deb
SHA
        ar p "$tool" data.tar.gz | tar -xzf -
        ar p "$keyring" data.tar.xz | tar -xJf -
        sha256sum "$tool" "$keyring" > "$output/bootstrap.sha256"
    )
    mirror=$(awk '$1 == "URIs:" { print $2; exit }' "$assets/debian-build.sources")
    "${network_cmd[@]}" unshare --mount --propagation private --pid --fork \
        env DEBOOTSTRAP_DIR="$bootstrap/usr/share/debootstrap" "$bootstrap/usr/sbin/debootstrap" \
        --arch=arm64 --variant=minbase --include=ca-certificates --force-check-sig \
        --keyring="$bootstrap/usr/share/keyrings/debian-archive-keyring.gpg" \
        trixie "$rootfs" "$mirror"
}

install_desktop_files() {
    "${root_cmd[@]}" install -D -m 0755 "$assets/desktop" "$rootfs/usr/local/sbin/ulix-desktop"
    "${root_cmd[@]}" install -D -m 0755 "$assets/session" "$rootfs/usr/local/sbin/ulix-session"
    "${root_cmd[@]}" install -D -m 0755 "$assets/ulix-audio" "$rootfs/usr/local/sbin/ulix-audio"
    "${root_cmd[@]}" install -d -m 0755 "$rootfs/etc/ulix"
    "${root_cmd[@]}" install -m 0644 "$assets/uml-xorg.conf" \
        "$assets/uml-xorg-glamor.conf" "$rootfs/etc/ulix/"
    # Seeds for the Xfce channels. ulix-desktop installs them into the
    # desktop user's channel directory whenever its marker differs from
    # their digest, then applies the DPI from the kernel command line to
    # the leaves it owns (Xft, GTK window scale, cursor, WM theme, panel
    # and desktop icon sizes) before xfconfd exists.
    "${root_cmd[@]}" install -m 0644 "$assets/xfce4-desktop.xml" "$rootfs/etc/ulix/xfce4-desktop.xml"
    "${root_cmd[@]}" install -m 0644 "$assets/xsettings.xml" "$rootfs/etc/ulix/xsettings.xml"
    "${root_cmd[@]}" install -m 0644 "$assets/xfwm4.xml" "$rootfs/etc/ulix/xfwm4.xml"
    # The ready marker the host waits for before it drops its boot
    # animation; xfce4-session runs the entry after the session clients.
    "${root_cmd[@]}" install -D -m 0755 "$assets/desktop-ready" \
        "$rootfs/usr/local/sbin/ulix-desktop-ready"
    "${root_cmd[@]}" install -D -m 0644 "$assets/ulix-desktop-ready.desktop" \
        "$rootfs/etc/xdg/autostart/ulix-desktop-ready.desktop"
    # The desktop is a systemd service that owns the serial console; the
    # base rootfs enables an autologin getty there, which is masked so no
    # login prompt competes with the X log on the host's console overlay.
    "${root_cmd[@]}" install -D -m 0644 "$assets/ulix-desktop.service" \
        "$rootfs/etc/systemd/system/ulix-desktop.service"
    "${root_cmd[@]}" install -d -m 0755 "$rootfs/etc/systemd/system/graphical.target.wants"
    "${root_cmd[@]}" ln -sfn /etc/systemd/system/ulix-desktop.service \
        "$rootfs/etc/systemd/system/graphical.target.wants/ulix-desktop.service"
    "${root_cmd[@]}" rm -f -- "$rootfs/etc/systemd/system/getty.target.wants/serial-getty@hvc0.service"
    "${root_cmd[@]}" rm -rf -- "$rootfs/etc/systemd/system/serial-getty@hvc0.service.d"
    "${root_cmd[@]}" ln -sfn /dev/null "$rootfs/etc/systemd/system/serial-getty@hvc0.service"
    # Boot to graphical: the desktop service is what graphical.target is for
    # on this image (there is no display manager), and the base rootfs
    # defaults to multi-user.target, which never reaches it.
    "${root_cmd[@]}" ln -sfn /usr/lib/systemd/system/graphical.target \
        "$rootfs/etc/systemd/system/default.target"
    # The desktop session runs as the default user, not root. The single
    # guest user gets passwordless sudo from this drop-in.
    "${root_cmd[@]}" install -D -m 0440 "$assets/sudoers" \
        "$rootfs/etc/sudoers.d/ulix-desktop"
}

install_debian_desktop() {
    "${root_cmd[@]}" cp -L -- /etc/resolv.conf "$rootfs/etc/resolv.conf"
    "${root_cmd[@]}" rm -f -- "$rootfs/etc/apt/sources.list"
    "${root_cmd[@]}" install -m 0644 "$assets/debian-build.sources" \
        "$rootfs/etc/apt/sources.list.d/debian.sources"

    mapfile -t packages < "$assets/debian-desktop.packages"
    "${network_cmd[@]}" unshare --mount --propagation private --pid --fork sh -s -- \
        "$rootfs" "${packages[@]}" <<'SH'
set -eu
root=$1
shift
mount -t proc proc "$root/proc"
mount -t tmpfs -o mode=0755 tmpfs "$root/dev"
mknod -m 0666 "$root/dev/null" c 1 3
mknod -m 0666 "$root/dev/zero" c 1 5
mknod -m 0666 "$root/dev/random" c 1 8
mknod -m 0666 "$root/dev/urandom" c 1 9
ln -s /proc/self/fd "$root/dev/fd"
printf '#!/bin/sh\nexit 101\n' > "$root/usr/sbin/policy-rc.d"
chmod 0755 "$root/usr/sbin/policy-rc.d"
export DEBIAN_FRONTEND=noninteractive
# Package tools must not read the heredoc that still feeds this shell.
chroot "$root" apt-get -o Acquire::Retries=2 -o APT::Update::Error-Mode=any update </dev/null
chroot "$root" apt-get -o Acquire::Retries=2 -o Dpkg::Use-Pty=0 \
    --no-install-recommends -y install "$@" </dev/null
chroot "$root" apt-get -o Acquire::Retries=2 -o Dpkg::Use-Pty=0 \
    --no-install-recommends -y upgrade </dev/null
test -z "$(chroot "$root" dpkg --audit)"
chroot "$root" apt-get clean
rm -- "$root/usr/sbin/policy-rc.d"

for group in input render; do
    chroot "$root" groupadd -f "$group"
done
chroot "$root" useradd -m -u 1000 -U -G adm,audio,video,plugdev,input,render,sudo \
    -s /bin/bash user
printf 'user:user\n' | chroot "$root" chpasswd
# HostFS slot 0 provides the Download directory when the app has permission.
install -d -m 0755 -o 1000 -g 1000 "$root/home/user/Download"
printf 'none\t/home/user/Download\thostfs\thostfs=0,uid=1000,gid=1000,nodev,nosuid,nofail\t0\t0\n' \
    >> "$root/etc/fstab"
# The shared root mirrors the host share table. The Download entry is a
# symlink to the hostfs mount; the session's Thunar bookmark points here.
install -d -m 0755 "$root/mnt/shared"
ln -s /home/user/Download "$root/mnt/shared/Download"
printf 'zh_CN.UTF-8 UTF-8\n' > "$root/etc/locale.gen"
chroot "$root" locale-gen </dev/null
chroot "$root" update-locale LANG=zh_CN.UTF-8 LANGUAGE=zh_CN:zh
# Make Xfce's Downloads shortcut open the HostFS mount in every locale.
chroot "$root" runuser -u user -- env LANG=zh_CN.UTF-8 \
    xdg-user-dirs-update --set DOWNLOAD /home/user/Download </dev/null
chroot "$root" gtk-update-icon-cache -f -t /usr/share/icons/hicolor
chroot "$root" update-desktop-database /usr/share/applications
SH
    "${root_cmd[@]}" rm -rf -- "$rootfs/var/lib/apt/lists"
    "${root_cmd[@]}" install -d -m 0755 "$rootfs/var/lib/apt/lists"
    "${root_cmd[@]}" install -m 0644 "$assets/debian.sources" \
        "$rootfs/etc/apt/sources.list.d/debian.sources"
}

install_guest_defaults() {
    "${root_cmd[@]}" install -D -m 0644 "$assets/network.network" \
        "$rootfs/etc/systemd/network/20-uml-ethernet.network"
    "${root_cmd[@]}" systemctl --root="$rootfs" enable \
        systemd-networkd.service systemd-resolved.service
    "${root_cmd[@]}" ln -sfn /run/systemd/resolve/stub-resolv.conf "$rootfs/etc/resolv.conf"
    printf 'ulix\n' | "${root_cmd[@]}" tee "$rootfs/etc/hostname" >/dev/null
    printf '127.0.0.1 localhost\n127.0.1.1 ulix\n::1 localhost ip6-localhost ip6-loopback\n' |
        "${root_cmd[@]}" tee "$rootfs/etc/hosts" >/dev/null
    "${root_cmd[@]}" truncate -s 0 "$rootfs/etc/machine-id"
    "${root_cmd[@]}" chroot "$rootfs" visudo -cf /etc/sudoers.d/ulix-desktop
    # Pre-build the fontconfig caches. Without them the device scans the CJK
    # fonts on first paint, which under UML is slow enough that the first
    # menu opens with missing glyphs; the caches are arm64 and their mtimes
    # survive the image, so they stay valid on the device.
    "${root_cmd[@]}" chroot "$rootfs" /usr/bin/fc-cache -f
    # The locale is generated in the install chroot; fix the system timezone
    # here so the console, Xfce clock and applications share it.
    "${root_cmd[@]}" ln -sfn /usr/share/zoneinfo/Asia/Shanghai "$rootfs/etc/localtime"
    printf 'Asia/Shanghai\n' | "${root_cmd[@]}" tee "$rootfs/etc/timezone" >/dev/null
    local cursor_dir="$rootfs/usr/share/icons/Adwaita/cursors"
    if [[ ! -s $cursor_dir/progress ]]; then
        printf 'Adwaita progress cursor is missing from the image\n' >&2
        exit 1
    fi
    # xfwm4 draws its loading feedback as a fixed-size bitmap; libXcursor
    # resolves it through the theme by bitmap hash. Adwaita's progress
    # animation has several sizes, but the legacy names are absent. Aliasing
    # them makes the loading cursor follow the physical Xcursor size instead
    # of staying at the fixed 32 px bitmap.
    local name
    for name in left_ptr_watch 08e8e1c95fe2fc01f976f1e063a24ccd \
                3ecb610c1bf2410f44200f48c40d3599; do
        if [[ ! -e $cursor_dir/$name && ! -L $cursor_dir/$name ]]; then
            "${root_cmd[@]}" ln -s progress "$cursor_dir/$name"
        fi
    done
}

profile=ulix-debian
size_mib=$(cat "$assets/disk-size-mib")
disk_id=ef56dbf8-3fa3-48f1-a696-0a8c70017e79
part_id=27f9eb92-7b9d-4a67-a01f-e829693ae33c
fs_id=9a53cbc9-f5ee-4a1c-8afb-21be579c1a9d
begin_guest_disk "$profile" "$1"

# wget and APT use lowercase proxy variables. Keep any caller-provided
# proxy across sudo for downloads in the build namespace.
export http_proxy=${http_proxy:-${HTTP_PROXY:-}}
export https_proxy=${https_proxy:-${HTTPS_PROXY:-}}
export no_proxy=${no_proxy:-${NO_PROXY:-}}
network_cmd=()
if (( EUID != 0 )); then
    network_cmd=(sudo -n --preserve-env=http_proxy,https_proxy,no_proxy)
fi
bootstrap_debian
install_desktop_files
install_debian_desktop
# Build the XIM bridge with the guest's own toolchain unless the caller
# supplied a cross-built binary. This keeps the build independent of the
# host distribution's xcb development packages.
ime_binary=
if [[ -n ${UML_X11_IME:-} ]]; then
    ime_binary=$(realpath -- "$UML_X11_IME")
else
    ime_binary="$work/uml-x11-ime"
    bash "$ulix/../graphics/guest/x11-ime/build-in-rootfs.sh" "$rootfs" "$ime_binary"
fi
UML_X11_IME="$ime_binary" bash "$ulix/../graphics/guest/x11-ime/stage.sh" "$rootfs" aarch64
install_guest_defaults
"${root_cmd[@]}" chroot "$rootfs" dpkg-query -W -f='${Package}\t${Version}\n' |
    LC_ALL=C sort > "$output/debian-packages.tsv"
cp -- "$assets/debian-build.sources" "$output/"
write_guest_disk "$profile" "$size_mib" "$disk_id" "$part_id" "$fs_id" sparse
