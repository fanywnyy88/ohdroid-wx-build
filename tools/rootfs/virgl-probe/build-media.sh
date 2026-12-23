#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

guest_args=
guest_source=guest.c
rebind=
venus_root=
extra_cflags=()
extra_libraries=()
case "${1:-}" in
    --gl|--gl-conditional) guest_args=$1; shift ;;
    --gbm-scanout) guest_source=gbm-scanout.c; shift ;;
    --gbm-crop) guest_source=gbm-scanout.c; guest_args=--crop; shift ;;
    --gbm-rebind) guest_source=gbm-scanout.c; rebind=driver; shift ;;
    --gbm-transport-rebind) guest_source=gbm-scanout.c; rebind=transport; shift ;;
    --gbm-explicit)
        guest_source=gbm-scanout.c
        guest_args=--explicit
        venus_root=$(realpath -- "${2:?--gbm-explicit requires a prepared Venus media directory}/root")
        extra_cflags=(-DUML_GBM_EXPLICIT_FENCE)
        extra_libraries=(/usr/lib64/libvulkan.so.1)
        shift 2
        ;;
esac
if (( $# != 3 )); then
    printf 'usage: %s [--gl|--gl-conditional|--gbm-scanout|--gbm-crop|--gbm-rebind|--gbm-transport-rebind|--gbm-explicit VENUS_MEDIA] BUSYBOX_ARM64_DEB VIRGL_HEADERS_DIRECTORY NEW_MEDIA_DIRECTORY\n' "$0" >&2
    exit 2
fi
test "$(uname -m)" = aarch64
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
busybox=$(realpath -- "$1")
printf 'c833be48abfa16bc19c4966ec93e289ff1ce5d2f1476cad3a57bd105378cd15c  %s\n' "$busybox" | sha256sum -c
virgl_headers=$(realpath -- "$2")
mkdir -- "$3"
out=$(cd -- "$3" && pwd -P)
root="$out/root"
mkdir -p "$root"/{bin,dev,proc,sys,tmp,lib,usr/lib64/dri,etc}
ar p "$busybox" data.tar.xz | tar -xJOf - ./usr/bin/busybox >"$root/bin/busybox"
chmod 755 "$root/bin/busybox"
ln -s busybox "$root/bin/sh"

cc -std=c11 -O2 -Wall -Wextra -Werror -Wl,-z,max-page-size=4096 \
    "${extra_cflags[@]}" -I"$virgl_headers" $(pkg-config --cflags libdrm gbm egl glesv2) "$here/$guest_source" \
    "$here/../gpu-probe/kms_scanout.c" -o "$root/bin/virgl-guest" \
    $(pkg-config --libs libdrm gbm egl glesv2) "${extra_libraries[@]}"
mesa=/usr/lib64/libEGL_mesa.so.0
dri=/usr/lib64/dri/virtio_gpu_dri.so
install -m 644 "$mesa" "$root$mesa"
install -m 644 "$dri" "$root$dri"
icd=()
if [[ -n $venus_root ]]; then
    for library in libvulkan_virtio.so libxcb-dri3.so.0 libxcb-present.so.0 libwayland-client.so.0; do
        install -m 755 "$venus_root/usr/lib64/$library" "$root/usr/lib64/$library"
    done
    install -m 644 "$venus_root/etc/venus-icd.json" "$root/etc/venus-icd.json"
    icd=("$root/usr/lib64/libvulkan_virtio.so")
    sha256sum "${icd[@]}" >"$out/guest-venus.sha256"
fi
LD_LIBRARY_PATH="$root/usr/lib64" ldd "$root/bin/virgl-guest" "$mesa" "$dri" "${icd[@]}" >"$out/guest-ldd.txt"
if grep -q 'not found' "$out/guest-ldd.txt"; then
    cat "$out/guest-ldd.txt" >&2
    exit 1
fi
awk '$2 == "=>" && $3 ~ /^\// {print $3; next} $1 ~ /^\// && $2 ~ /^\(/ {print $1}' \
    "$out/guest-ldd.txt" | sort -u >"$out/guest-libraries.txt"
while IFS= read -r library; do
    if [[ $library == "$root/"* ]]; then
        continue
    fi
    install -D -m 755 "$library" "$root$library"
done <"$out/guest-libraries.txt"
rpm -qf $(realpath "$mesa") $(realpath "$dri") >"$out/guest-mesa-rpm.txt"
sha256sum "$mesa" "$dri" >"$out/guest-mesa.sha256"
printf '{"file_format_version":"1.0.0","ICD":{"library_path":"libEGL_mesa.so.0"}}\n' >"$root/etc/egl-mesa.json"
if [[ -n $guest_args ]]; then
    printf '%s\n' "$guest_args" >"$root/etc/virgl-guest-argument"
fi
if [[ -n $rebind ]]; then
    install -m 755 "$here/../gpu-probe/rebind.sh" "$root/bin/gpu-rebind"
    printf '%s\n' "$rebind" >"$root/etc/rebind-mode"
fi

cat >"$root/init" <<'INIT'
#!/bin/sh
set -e
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
export PATH=/bin LD_LIBRARY_PATH=/usr/lib64
export __EGL_VENDOR_LIBRARY_FILENAMES=/etc/egl-mesa.json LIBGL_DRIVERS_PATH=/usr/lib64/dri
if [ -f /etc/venus-icd.json ]; then
    export VK_ICD_FILENAMES=/etc/venus-icd.json venus_implicit_fencing=true
fi
echo UML_VIRGL_GUEST_INIT
if [ -f /etc/virgl-guest-argument ]; then set -- "$(/bin/busybox cat /etc/virgl-guest-argument)"; else set --; fi
if [ -x /bin/gpu-rebind ]; then
    exec /bin/gpu-rebind "$(/bin/busybox cat /etc/rebind-mode)" UML_VIRGL_REBIND \
        UML_VIRGL_GBM_SCANOUT=pass /bin/virgl-guest
fi
/bin/virgl-guest "$@" || echo "UML_VIRGL_GUEST_EXIT=$?"
while :; do /bin/busybox sleep 60; done
INIT
chmod 755 "$root/init"
(cd "$root" && find . -print0 | sort -z | cpio --null --quiet -o -H newc --reproducible --owner 0:0) \
    | gzip -n -c >"$out/initramfs.cpio.gz"
# The existing GPU HAP launch path supplies a block seed. This probe runs from initramfs.
head -c $((512 * 1024 * 1024)) /dev/zero | gzip -n -1 -c >"$out/unused-disk.img.gz"
