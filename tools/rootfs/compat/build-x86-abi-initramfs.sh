#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 4 || $# > 6 )); then
    printf 'usage: %s OHOS_NDK GEN_INIT_CPIO BUSYBOX_X86_64 OUTPUT.cpio.gz [KERNARIUM_X86_PROBE_DIR [x86|x86-exceptions|x86-memory|x86-slice|x86-accounting|x86-tso]]\n' "$0" >&2
    exit 2
fi
suite=${6:-x86}
case "$suite" in
    x86|x86-exceptions) probes=(exception-probe exception-probe32) ;;
    x86-memory|x86-slice) probes=(code-change-probe code-change-probe32 fork-cow-probe fork-cow-probe32
        fork-flush-probe page-cache-flush-probe) ;;
    x86-accounting) probes=(fork-flush-probe page-cache-flush-probe) ;;
    x86-tso) probes=(tso-litmus-probe tso-litmus-probe32) ;;
    *) printf 'unknown x86 ABI probe suite %s\n' "$suite" >&2; exit 2 ;;
esac
if [[ $suite == x86-slice ]]; then probes+=(exception-probe exception-probe32); fi

llvm=$(realpath "$1")/llvm/bin
generator=$(realpath "$2")
busybox=$(realpath "$3")
output=$(realpath -m "$4")
source_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
"$llvm/llvm-readelf" -h "$busybox" | grep -q 'Machine:.*X86-64'
mkdir -p -- "$(dirname "$output")"
work=$(mktemp -d "$(dirname "$output")/.x86-abi.XXXXXX")
trap 'rm -rf -- "$work"' EXIT

for arch in x86_64 i386; do
    "$llvm/clang" --target="$arch-linux-gnu" -fuse-ld=lld -nostdlib -static \
        "$source_dir/x86-int80.S" -o "$work/int80-$arch"
done
"$llvm/clang" --target=x86_64-linux-gnu -fuse-ld=lld -O2 -Wall -Wextra -Werror \
    -ffreestanding -fno-stack-protector -nostdlib -static -Wl,-no-pie \
    "$source_dir/x86-tls.c" -o "$work/x86-tls"
cp "$busybox" "$work/busybox"
cat > "$work/init" <<'EOF'
#!/bin/busybox sh
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
/bin/busybox uname -m
if /opt/int80-x86_64 && /opt/int80-i386 && /opt/x86-tls; then
    echo UML_X86_LINUX_ABI=pass
else
    echo UML_X86_LINUX_ABI=fail
fi
if [ -x /opt/kernarium/run-kernarium-abi ]; then
    suite=$(/bin/busybox cat /opt/kernarium/suite)
    status=0
    case "$suite" in
        x86-memory|x86-slice|x86-accounting|x86-tso) /bin/busybox mount -t tmpfs tmpfs /tmp || status=$? ;;
    esac
    if [ "$status" -eq 0 ]; then
        PATH=/bin /opt/kernarium/run-kernarium-abi "$suite" || status=$?
    fi
    printf 'UML_X86_INIT_PROBE_EXIT=%s\n' "$status"
fi
while :; do /bin/busybox sleep 30; done
EOF
cat > "$work/files" <<'EOF'
dir /bin 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /dev 0755 0 0
dir /opt 0755 0 0
dir /tmp 01777 0 0
nod /dev/console 0600 0 0 c 5 1
file /bin/busybox busybox 0755 0 0
file /init init 0755 0 0
file /opt/int80-x86_64 int80-x86_64 0755 0 0
file /opt/int80-i386 int80-i386 0755 0 0
file /opt/x86-tls x86-tls 0755 0 0
EOF
if (( $# >= 5 )); then
    printf 'dir /opt/kernarium 0755 0 0\nnod /dev/null 0666 0 0 c 1 3\n' >> "$work/files"
    printf '%s\n' "$suite" > "$work/suite"
    printf 'file /opt/kernarium/suite suite 0644 0 0\n' >> "$work/files"
    for probe in run-kernarium-abi "${probes[@]}"; do
        install -m 755 "$5/$probe" "$work/$probe"
        printf 'file /opt/kernarium/%s %s 0755 0 0\n' "$probe" "$probe" >> "$work/files"
    done
    if [[ $suite == x86-memory || $suite == x86-slice ]]; then
        install -m 755 "$source_dir/run-kernarium-x86-memory" "$work/run-kernarium-x86-memory"
        printf 'file /opt/kernarium/run-kernarium-x86-memory run-kernarium-x86-memory 0755 0 0\n' >> "$work/files"
    fi
    if [[ $suite == x86-slice ]]; then
        install -m 755 "$source_dir/run-kernarium-x86-slice" "$work/run-kernarium-x86-slice"
        printf 'file /opt/kernarium/run-kernarium-x86-slice run-kernarium-x86-slice 0755 0 0\n' >> "$work/files"
    fi
    for applet in cat dirname grep mktemp rm sh timeout uname; do
        printf 'slink /bin/%s busybox 0777 0 0\n' "$applet" >> "$work/files"
    done
fi
(cd "$work" && "$generator" -t 0 files) | gzip -n > "$work/initramfs.cpio.gz"
mv -- "$work/initramfs.cpio.gz" "$output"
