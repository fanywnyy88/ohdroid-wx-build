#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

image_mode=
virgl_source=
case ${1:-} in
  --linear-image|--prime-image|--prime-flips|--prime-modeset|--prime-explicit|--prime-share|--prime-rebind) image_mode=$1; shift ;;
  --prime-readers)
    image_mode=$1
    virgl_source=${2:?--prime-readers requires the virglrenderer source tree}
    shift 2
    ;;
esac
if (( $# != 2 )); then
    printf 'usage: %s [--linear-image|--prime-image|--prime-flips|--prime-modeset|--prime-explicit|--prime-share|--prime-rebind|--prime-readers VIRGLRENDERER_SOURCE] BUSYBOX_ARM64_DEB NEW_MEDIA_DIRECTORY\n' "$0" >&2
    exit 2
fi
test "$(uname -m)" = aarch64
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
busybox=$(realpath -- "$1")
printf 'c833be48abfa16bc19c4966ec93e289ff1ce5d2f1476cad3a57bd105378cd15c  %s\n' "$busybox" | sha256sum -c
mkdir -- "$2"
out=$(realpath -- "$2")
root="$out/root"
mkdir -p "$root"/{bin,dev,proc,sys,tmp,usr/lib64,etc} "$out/packages"
ar p "$busybox" data.tar.xz | tar -xJOf - ./usr/bin/busybox >"$root/bin/busybox"
chmod 755 "$root/bin/busybox"
ln -s busybox "$root/bin/sh"

while read -r digest path library; do
    deb="$out/packages/${path##*/}"
    curl -fLsS --retry 2 "https://deb.debian.org/debian/$path" -o "$deb"
    printf '%s  %s\n' "$digest" "$deb" | sha256sum -c
    ar p "$deb" data.tar.xz | tar -xJOf - "./usr/lib/aarch64-linux-gnu/$library" >"$root/usr/lib64/$library"
    chmod 755 "$root/usr/lib64/$library"
done <<'PACKAGES'
b73e1b64f26d55c981339533f3eb64397fda4a8e86dd5593ed15e1c48711141d pool/main/m/mesa/mesa-vulkan-drivers_25.0.7-2+deb13u1_arm64.deb libvulkan_virtio.so
247bf758dd78d6c285fdd47942ddacf4a3189fd50de4f0891c9bd9aea12da3a1 pool/main/libx/libxcb/libxcb-dri3-0_1.17.0-2+b1_arm64.deb libxcb-dri3.so.0.1.0
73521d715554a2230901d1d480465d6358b3083a5ce8801639595ffde6f31441 pool/main/libx/libxcb/libxcb-present0_1.17.0-2+b1_arm64.deb libxcb-present.so.0.0.0
8abdc649e46470548c545f827e16f52e1bc16d05d4a3794e6dedb2d74ce58c9a pool/main/w/wayland/libwayland-client0_1.23.1-3_arm64.deb libwayland-client.so.0.23.1
PACKAGES
ln -s libxcb-dri3.so.0.1.0 "$root/usr/lib64/libxcb-dri3.so.0"
ln -s libxcb-present.so.0.0.0 "$root/usr/lib64/libxcb-present.so.0"
ln -s libwayland-client.so.0.23.1 "$root/usr/lib64/libwayland-client.so.0"

vulkan_loader=/usr/lib64/libvulkan.so.1
cc -std=c11 -O2 -Wall -Wextra -Werror -Wl,-z,max-page-size=4096 \
    $(pkg-config --cflags libdrm) "$here/guest.c" "$here/../gpu-probe/kms_scanout.c" \
    "$vulkan_loader" $(pkg-config --libs libdrm) -o "$root/bin/venus-guest"
cc -std=c11 -O2 -Wall -Wextra -Werror -Wl,-z,max-page-size=4096 \
    "$here/headless.c" "$vulkan_loader" -o "$root/bin/venus-headless"
if [[ -n $virgl_source ]]; then
    cc -std=c11 -O2 -Wall -Wextra -Werror -Wl,-z,max-page-size=4096 \
        -I "$virgl_source/src" $(pkg-config --cflags libdrm) "$here/prime-readers.c" \
        "$vulkan_loader" $(pkg-config --libs libdrm) -o "$root/bin/venus-prime-readers"
fi
LD_LIBRARY_PATH="$root/usr/lib64" ldd -r "$root/bin/venus-guest" "$root/usr/lib64/libvulkan_virtio.so" >"$out/guest-ldd.txt"
if grep -E 'not found|undefined symbol' "$out/guest-ldd.txt"; then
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

printf '{"file_format_version":"1.0.0","ICD":{"library_path":"libvulkan_virtio.so","api_version":"1.3.0"}}\n' >"$root/etc/venus-icd.json"
if [[ -n $image_mode ]]; then
    printf '%s\n' "$image_mode" >"$root/etc/venus-image-mode"
fi
if [[ $image_mode == --prime-rebind ]]; then
    install -m 755 "$here/../gpu-probe/rebind.sh" "$root/bin/gpu-rebind"
fi
cat >"$root/init" <<'INIT'
#!/bin/sh
set -e
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/console >/dev/console 2>&1
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
export PATH=/bin LD_LIBRARY_PATH=/usr/lib64 VK_ICD_FILENAMES=/etc/venus-icd.json
export VN_DEBUG=init
if [ -f /etc/venus-image-mode ]; then set -- "$(/bin/busybox cat /etc/venus-image-mode)"; else set --; fi
if [ "${1:-}" = --prime-readers ]; then
    /bin/busybox timeout 60 /bin/venus-prime-readers || echo "UML_PRIME_READERS_EXIT=$?"
    while :; do /bin/busybox sleep 60; done
fi
if [ "${1:-}" = --prime-rebind ]; then
    export venus_implicit_fencing=true
    exec /bin/gpu-rebind transport UML_VENUS_REBIND UML_VENUS_GUEST_RESULT=pass /bin/venus-guest --prime-explicit
fi
/bin/busybox timeout 20 /bin/venus-headless || echo "UML_VENUS_HEADLESS_EXIT=$?"
if [ "${1:-}" = --prime-flips ] || [ "${1:-}" = --prime-modeset ] || [ "${1:-}" = --prime-share ]; then
    /bin/busybox timeout 20 /bin/venus-headless --window-size || echo "UML_VENUS_HEADLESS_WINDOW_SIZE_EXIT=$?"
fi
if [ "${1:-}" = --prime-explicit ]; then
    export venus_implicit_fencing=true
fi
/bin/venus-guest "$@" || echo "UML_VENUS_GUEST_EXIT=$?"
while :; do /bin/busybox sleep 60; done
INIT
chmod 755 "$root/init"
(cd "$root" && find . -print0 | sort -z | cpio --null --quiet -o -H newc --reproducible --owner 0:0) \
    | gzip -n -c >"$out/initramfs.cpio.gz"
