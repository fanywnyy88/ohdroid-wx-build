#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 3 || $# > 4 )); then
    printf 'usage: %s PATCHED_LINUX_SOURCE PATCHED_KBUILD_OUT NEW_WORK [STOCK_IMAGE]\n' "$0" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
source=$(realpath -- "$1")
kernel=$(realpath -- "$2")
work=$(realpath -m -- "$3")
stock=
if (( $# == 4 )); then
    stock=$(realpath -- "$4")
fi
mkdir -- "$work"
cd -- "$work"
install -D -m 644 -- "$source/include/uapi/linux/android/binder.h" include/linux/android/binder.h
install -m 644 -- "$source/drivers/accesstokenid/access_tokenid.h" include/access_tokenid.h
"${CROSS_COMPILE:-aarch64-linux-gnu-}gcc" -static -O2 -Wall -Wextra -Werror \
    -I include --output=access-token-probe "$here/access-token-probe.c"
cat > initramfs.list <<'EOF'
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
file /init access-token-probe 0755 0 0
EOF
"$kernel/usr/gen_init_cpio" initramfs.list | gzip -n > initramfs.cpio.gz

boot() {
    timeout 45s "${QEMU_SYSTEM_AARCH64:-qemu-system-aarch64}" -M virt -cpu cortex-a57 \
        -smp 2 -m 512 -display none -monitor none -serial stdio -audio none \
        -kernel "$1" -initrd initramfs.cpio.gz \
        -append 'console=ttyAMA0 rdinit=/init panic=1 loglevel=6' | tr -d '\r' | tee "$2"
}

boot "$kernel/arch/arm64/boot/Image" patched.log
for marker in TOKEN_POLICY BINDER_SYNC BINDER_ONEWAY_FD ACCESS_TOKEN_PROBE; do
    grep -Fxq "HONGYUN_$marker=pass" patched.log
done
if [[ -n $stock ]]; then
    boot "$stock" baseline.log
    grep -Fxq 'HONGYUN_IPC_FAIL open AccessToken device (errno=2)' baseline.log
fi
