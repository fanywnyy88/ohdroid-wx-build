#!/usr/bin/env bash
set -euo pipefail

ltp=
arm_memory=
if [[ ${1:-} == --ltp && $# -ge 5 ]]; then
    ltp=$(realpath -- "$2")
    shift 2
elif [[ ${1:-} == --arm-memory && $# == 5 ]]; then
    arm_memory=$(realpath -- "$2")
    shift 2
fi
if [[ $# != 3 && $# != 4 && ( $# != 5 || $5 != ubuntu-system ) ]]; then
    printf 'usage: %s [--ltp LTP_GUEST_DIR] GEN_INIT_CPIO BUSYBOX_DEB OUTPUT.cpio.gz [KERNARIUM_CHECKOUT_FOR_UBUNTU [ubuntu-system]]\n' "$0" >&2
    printf '       %s --arm-memory ARM_MEMORY_PROBE_DIR GEN_INIT_CPIO BUSYBOX_DEB OUTPUT.cpio.gz\n' "$0" >&2
    exit 2
fi

generator=$(realpath -- "$1")
package=$(realpath -- "$2")
source_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
mkdir -p -- "$(dirname -- "$3")"
output_dir=$(cd -- "$(dirname -- "$3")" && pwd -P)
output="$output_dir/$(basename -- "$3")"

expected=c833be48abfa16bc19c4966ec93e289ff1ce5d2f1476cad3a57bd105378cd15c
printf '%s  %s\n' "$expected" "$package" | sha256sum --status -c -

work=$(mktemp -d "$output_dir/.initramfs.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
ar p "$package" data.tar.xz | tar -xJOf - ./usr/bin/busybox > "$work/busybox"

# Paths in the manifest are resolved relative to the generator's directory.
if [[ -n $arm_memory ]]; then
    cp -- "$source_dir/compat/run-kernarium-arm-memory" "$work/init"
elif (( $# >= 4 )); then
    pin=$(cat "$source_dir/../../kernel/mainline-6.18/kernarium.rev")
    git -C "$4" show "$pin:tools/rootfs/boot-ramdisk/init" > "$work/init"
    git -C "$4" show "$pin:tools/rootfs/starter/boot.env" |
        sed 's/^UML_BOOT_GROW=1$/UML_BOOT_GROW=0/' > "$work/boot.env"
    if (( $# == 4 )); then
        printf 'UML_BOOT_ENTRY=/usr/local/sbin/uml-init\n' >> "$work/boot.env"
    fi
else
    cp -- "$source_dir/init" "$work/init"
fi
cat > "$work/files" <<'EOF'
dir /bin 0755 0 0
dir /dev 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /tmp 01777 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /init init 0755 0 0
file /bin/busybox busybox 0755 0 0
slink /bin/sh busybox 0777 0 0
slink /bin/cat busybox 0777 0 0
slink /bin/ls busybox 0777 0 0
slink /bin/sleep busybox 0777 0 0
slink /bin/uname busybox 0777 0 0
EOF
if (( $# >= 4 )); then
    cat >> "$work/files" <<'EOF'
dir /newroot 0755 0 0
file /boot.env boot.env 0644 0 0
slink /bin/mount busybox 0777 0 0
slink /bin/switch_root busybox 0777 0 0
EOF
fi
if [[ -n $arm_memory ]]; then
    cat >> "$work/files" <<'EOF'
dir /opt 0755 0 0
dir /opt/kernarium 0755 0 0
dir /lib 0755 0 0
nod /dev/zero 0666 0 0 c 1 5
slink /bin/mount busybox 0777 0 0
slink /bin/timeout busybox 0777 0 0
EOF
    for probe in tlb_runs uaccess_fork_cow uaccess_fork_isolation uaccess_userfaultfd write_only_mapping; do
        install -m 755 "$arm_memory/$probe" "$work/$probe"
        printf 'file /opt/kernarium/%s %s 0755 0 0\n' "$probe" "$probe" >> "$work/files"
    done
    for lib in ld-linux-aarch64.so.1 libc.so.6 libgcc_s.so.1 libm.so.6 libstdc++.so.6; do
        install -m 755 "$arm_memory/lib/$lib" "$work/$lib"
        printf 'file /lib/%s %s 0755 0 0\n' "$lib" "$lib" >> "$work/files"
    done
fi
if [[ -n $ltp ]]; then
    cp -a -- "$ltp" "$work/ltp"
    ltp_prefix=/opt/ltp
    if (( $# >= 4 )); then
        ltp_prefix=/payload/opt/ltp
        printf 'dir /payload 0755 0 0\ndir /payload/opt 0755 0 0\n' >> "$work/files"
    else
        printf '%s\n' 'root:x:0:0:root:/root:/bin/sh' 'nobody:x:65534:65534:nobody:/nonexistent:/bin/false' > "$work/passwd"
        cat >> "$work/files" <<'EOF'
dir /etc 0755 0 0
file /etc/passwd passwd 0644 0 0
dir /opt 0755 0 0
slink /bin/dirname busybox 0777 0 0
slink /bin/timeout busybox 0777 0 0
EOF
    fi
    cat >> "$work/files" <<EOF
dir $ltp_prefix 0755 0 0
dir $ltp_prefix/testcases 0755 0 0
dir $ltp_prefix/testcases/bin 0755 0 0
file $ltp_prefix/cases.tsv ltp/cases.tsv 0644 0 0
file $ltp_prefix/run-ltp ltp/run-ltp 0755 0 0
EOF
    if [[ -f $work/ltp/kernel.config ]]; then
        printf 'file %s/kernel.config ltp/kernel.config 0644 0 0\n' "$ltp_prefix" >> "$work/files"
    fi
    while IFS=$'\t' read -r name limit; do
        [[ $name =~ ^[a-zA-Z0-9_]+$ && $limit =~ ^[0-9]+$ && -x $work/ltp/testcases/bin/$name ]]
        printf 'file %s/testcases/bin/%s ltp/testcases/bin/%s 0755 0 0\n' "$ltp_prefix" "$name" "$name"
    done < "$work/ltp/cases.tsv" >> "$work/files"
fi

(cd -- "$work" && "$generator" -t 0 files) | gzip -n > "$work/initramfs.cpio.gz"
mv -f -- "$work/initramfs.cpio.gz" "$output"
sha256sum -- "$output"
