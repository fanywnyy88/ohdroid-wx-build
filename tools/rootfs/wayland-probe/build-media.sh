#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

mode=gles
extent=640x480
soak_frames=0
virgl_source=
lifecycle=0
recovery=0
case ${1:-} in
    --gl|--vulkan|--mixed) mode=${1#--}; shift ;;
    --mixed-720p) mode=mixed; extent=1280x720; shift ;;
    --mixed-soak) mode=mixed; extent=1280x720; soak_frames=18000; shift ;;
    --wsi-lifecycle) mode=mixed; extent=1280x720; soak_frames=18000; lifecycle=1; shift ;;
    --prime-readers|--wsi-recovery)
        mode=mixed; extent=1280x720; soak_frames=18000
        if [[ $1 == --wsi-recovery ]]; then lifecycle=1; recovery=1; fi
        virgl_source=$(realpath -e -- "${2:?requires a virglrenderer source tree}")
        shift 2 ;;
esac
if (( $# != 2 )); then
    printf 'usage: %s [--gl|--vulkan|--mixed|--mixed-720p|--mixed-soak|--wsi-lifecycle|--wsi-recovery VIRGL_SOURCE|--prime-readers VIRGL_SOURCE] BUSYBOX_ARM64_DEB NEW_MEDIA_DIRECTORY\n' "$0" >&2
    exit 2
fi
test "$(uname -m)" = aarch64
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
busybox=$(realpath -- "$1")
printf 'c833be48abfa16bc19c4966ec93e289ff1ce5d2f1476cad3a57bd105378cd15c  %s\n' "$busybox" | sha256sum -c
mkdir -- "$2"
out=$(realpath -- "$2")
root="$out/root"
mkdir -p "$root"/{bin,dev,proc,sys,run,tmp,etc,usr/lib} "$out/packages"
ar p "$busybox" data.tar.xz | tar -xJOf - ./usr/bin/busybox >"$root/bin/busybox"
chmod 755 "$root/bin/busybox"
ln -s busybox "$root/bin/sh"
ln -s usr/lib "$root/lib"
ln -s aarch64-linux-gnu/ld-linux-aarch64.so.1 "$root/usr/lib/ld-linux-aarch64.so.1"

extract_package() {
    local destination=$1 digest=$2 path=$3
    shift 3
    local deb="$out/packages/${path##*/}"
    if [[ -n ${UML_WAYLAND_DEB_CACHE:-} && -f $UML_WAYLAND_DEB_CACHE/${path##*/} ]]; then
        deb="$UML_WAYLAND_DEB_CACHE/${path##*/}"
    elif [[ ! -f $deb ]]; then
        curl -fLsS --retry 2 "https://deb.debian.org/debian/$path" -o "$deb"
    fi
    printf '%s  %s\n' "$digest" "$deb" | sha256sum -c --status
    ar p "$deb" data.tar.xz | tar -xJf - -C "$destination" -- "$@"
}
export -f extract_package
export out
load_manifest() {
    sed '/^#/d' "$2" | xargs -r -P 8 -d '\n' -I '{}' \
        bash -c 'read -r -a fields <<<"$2"; extract_package "$1" "${fields[@]}"' _ "$1" '{}'
}
load_manifest "$root" "$here/debian-arm64.tsv"
if [[ $mode == mixed ]]; then
    load_manifest "$root" "$here/debian-desktop.tsv"
    install -m 644 "$here/weston-mixed.ini" "$root/etc/weston-mixed.ini"
    printf '%s\n' "$extent" > "$root/etc/weston-mixed-extent"
    printf '\n[output]\nname=Virtual-1\nmode=%s\n' "$extent" >> "$root/etc/weston-mixed.ini"
fi
if [[ -n ${UML_WAYLAND_START_HOOK:-} ]]; then
    install -m 755 "$UML_WAYLAND_START_HOOK" "$root/etc/weston-start"
fi

if [[ $mode != gles ]]; then
    build="$out/build"
    mkdir "$build"
    load_manifest "$build" "$here/debian-build.tsv"
    libs="$root/usr/lib/aarch64-linux-gnu"
    xml="$build/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml"
    scanner=("$libs/ld-linux-aarch64.so.1" --library-path "$libs" "$build/usr/bin/wayland-scanner")
    "${scanner[@]}" client-header "$xml" "$build/xdg-shell-client-protocol.h"
    "${scanner[@]}" private-code "$xml" "$build/xdg-shell-protocol.c"
    client_sources=("$here/window.c" "$build/xdg-shell-protocol.c")
    client_flags=(-std=c11 -O2 -Werror -Wall -Wextra -Wl,-z,max-page-size=4096
        -I"$build/usr/include" -I"$build")
    if (( soak_frames )); then
        client_flags+=("-DUML_WAYLAND_SOAK_FRAMES=$soak_frames")
    fi
    if [[ $mode == gl || $mode == mixed ]]; then
        cc "${client_flags[@]}" "$here/desktop-gl.c" "${client_sources[@]}" \
            "$libs/libwayland-client.so.0" "$libs/libwayland-egl.so.1" "$libs/libEGL.so.1" \
            -o "$root/bin/desktop-gl"
    fi
    if [[ -n $virgl_source ]]; then
        cc "${client_flags[@]}" -I"$virgl_source/src" $(pkg-config --cflags libdrm) \
            "$here/../venus-probe/prime-readers.c" "$libs/libdrm.so.2" "$libs/libvulkan.so.1" \
            -o "$root/bin/venus-prime-readers"
    fi
    if (( lifecycle )); then
        lifecycle_src="$here/../venus-probe/wsi-lifecycle.c"
        cc "${client_flags[@]}" -DUML_WSI_WAYLAND "$lifecycle_src" "${client_sources[@]}" \
            "$libs/libwayland-client.so.0" "$libs/libvulkan.so.1" -o "$root/bin/venus-wsi-wayland"
        cc "${client_flags[@]}" "$lifecycle_src" "$libs/libxcb.so.1" "$libs/libvulkan.so.1" \
            -o "$build/venus-wsi-xcb"
        if (( recovery )); then touch "$root/etc/weston-wsi-recovery"; fi
    elif [[ -z $virgl_source && ( $mode == vulkan || $mode == mixed ) ]]; then
        cc "${client_flags[@]}" -DUML_VENUS_WAYLAND "$here/../venus-probe/headless.c" "${client_sources[@]}" \
            "$libs/libwayland-client.so.0" "$libs/libvulkan.so.1" -o "$root/bin/venus-wayland"
    fi
fi

install -m 755 "$here/init" "$root/init"
(cd "$root" && find . -print0 | sort -z | cpio --null --quiet -o -H newc --reproducible --owner 0:0) \
    | gzip -n -1 -c >"$out/initramfs.cpio.gz"
