#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

weston_gl=0
windows=0
wine_windows=0
wine_bits=64
if [[ ${1:-} == --weston-gl ]]; then
    weston_gl=1
    shift
fi
if [[ ${1:-} == --x11-windows ]]; then
    weston_gl=1
    windows=1
    shift
fi
if [[ ${1:-} == --wine-windows ]]; then
    weston_gl=1
    wine_windows=1
    shift
fi
if [[ ${1:-} == --wine-pe32 ]]; then
    weston_gl=1
    wine_windows=1
    wine_bits=32
    shift
fi
if (( $# != 4 )); then
    printf 'usage: %s [--weston-gl|--x11-windows|--wine-windows|--wine-pe32] BASE_MEDIA GEN_INIT_CPIO PROBES NEW_MEDIA\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
base=$(realpath -e -- "$1")
cpio=$(realpath -e -- "$2")
probes=$(realpath -e -- "$3")
out=$(realpath -m -- "$4")
probe_path=/usr/local/libexec/winetong-gpu-smoke
disk=winetong-ubuntu-amd64.img.gz
archive=winetong-initramfs.cpio.gz

(cd "$base" && sha256sum -c SHA256SUMS)
mkdir -- "$out"
cp -r -- "$base/ramdisk" "$out/ramdisk"
cp -- "$base/packages.tsv" "$out/"
ln -s -- "$base/$disk" "$out/"

ramdisk=$out/ramdisk
install -m 0755 "$tests/../guest/init" "$ramdisk/uml-init"
install -m 0755 "$tests/../guest/wine-session" "$ramdisk/wine-session"
install -m 0755 "$tests/gpu-smoke-run" "$ramdisk/gpu-smoke-run"
printf '#!/bin/sh\nWINETONG_GPU_SMOKE=1 WINETONG_GPU_X11=%d WINETONG_GPU_WIN=%d exec /usr/local/sbin/uml-init\n' \
    "$windows" "$wine_windows" > "$ramdisk/gpu-smoke-init"
if (( weston_gl )); then
    sed -i 's/^renderer=pixman$/renderer=gl/' "$ramdisk/weston.ini"
    grep -Fxq 'renderer=gl' "$ramdisk/weston.ini"
fi
sed -i "s|^UML_BOOT_ENTRY=/usr/local/sbin/uml-init$|UML_BOOT_ENTRY=$probe_path/init|" "$ramdisk/boot.env"
grep -Fxq "UML_BOOT_ENTRY=$probe_path/init" "$ramdisk/boot.env"
printf 'dir /payload%s 0755 0 0\nfile /payload%s/init gpu-smoke-init 0755 0 0\nfile /payload%s/run gpu-smoke-run 0755 0 0\n' \
    "$probe_path" "$probe_path" "$probe_path" >> "$ramdisk/files"
artifacts=(virgl-guest venus-guest libvulkan_virtio.so virtio_icd.json)
if (( windows )); then
    artifacts+=(glxinfo glxgears vkcube)
    install -m 0755 "$tests/gpu-x11-run" "$ramdisk/gpu-x11-run"
    printf 'file /payload%s/run-x11 gpu-x11-run 0755 0 0\n' "$probe_path" >> "$ramdisk/files"
fi
if (( wine_windows )); then
    artifacts+=(gpu-wgl.exe gpu-vulkan.exe)
    install -m 0755 "$tests/gpu-wine-run" "$ramdisk/gpu-wine-run"
    printf 'file /payload%s/run-wine gpu-wine-run 0755 0 0\n' "$probe_path" >> "$ramdisk/files"
fi
for artifact in "${artifacts[@]}"; do
    mode=0644
    input="$probes/$artifact"
    if [[ "$artifact" == *.exe ]]; then
        if (( wine_bits == 32 )); then
            input="$probes/pe32/$artifact"
            file -b "$input" | grep -Eq '^PE32 .*Intel 80386'
        else
            file -b "$input" | grep -Eq '^PE32\+.*x86-64'
        fi
    elif [[ "$artifact" != *.json ]]; then
        file -b "$input" | grep -q 'ELF 64-bit.*x86-64'
        mode=0755
    fi
    install -m "$mode" "$input" "$ramdisk/$artifact"
    printf 'file /payload%s/%s %s %s 0 0\n' "$probe_path" "$artifact" "$artifact" "$mode" >> "$ramdisk/files"
done

(cd "$ramdisk" && "$cpio" -t 0 files) | gzip -n > "$out/$archive"
(cd "$out" && sha256sum "$archive" "$disk" > SHA256SUMS)
