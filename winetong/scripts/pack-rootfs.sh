#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# pack-rootfs.sh — the single disk-packing entry for WineTong boot media.
#
# Usage (repo root):
#   bash winetong/scripts/pack-rootfs.sh ROOTFS OUTPUT_DIR
#
# ROOTFS is a prepared Ubuntu amd64 tree (guest/build-rootfs.sh output, or the
# staged product rootfs). OUTPUT_DIR must already exist and receives:
#   winetong-ubuntu-amd64.img.gz  GPT disk whose first partition is ext4(ROOTFS)
#   SHA256SUMS                    one entry: the disk archive
#   partition-table.json          sfdisk description of the same disk
#
# The kernel mounts the first partition directly as root; no initramfs is
# involved. The GPT size comes from guest/disk-size-mib. mkfs.ext4 -d and
# e2fsck need passwordless sudo because device nodes and root ownership in
# ROOTFS must survive into the filesystem. The raw disk and ext4 work files are
# removed after compression; ROOTFS itself is left untouched.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s ROOTFS OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
rootfs=$(realpath -e -- "$1")
output=$(realpath -e -- "$2")
[[ -d $rootfs ]] || {
    printf 'rootfs is not a directory: %s\n' "$rootfs" >&2
    exit 1
}
[[ -d $output ]] || {
    printf 'output directory does not exist: %s\n' "$output" >&2
    exit 1
}

say() {
    printf '[pack-rootfs] %s\n' "$*"
}

# Payload contract of the direct-root boot: the kernel execs
# /usr/local/sbin/uml-init from this tree, and init starts the session and
# Weston from their final absolute paths. CONFIG_DEVTMPFS_MOUNT is off, so the
# kernel opens /dev/console from the root filesystem before init mounts
# devtmpfs; the other listed nodes keep early userspace (and e2fsck tools)
# working until that mount happens.
for required in \
    usr/local/sbin/uml-init \
    usr/local/libexec/winetong-session \
    etc/winetong/weston.ini; do
    [[ -f $rootfs/$required ]] || {
        printf 'rootfs is missing %s\n' "$required" >&2
        exit 1
    }
done
[[ -x $rootfs/usr/local/sbin/uml-init ]] || {
    printf 'rootfs uml-init is not executable\n' >&2
    exit 1
}
[[ -x $rootfs/usr/local/libexec/winetong-session ]] || {
    printf 'rootfs winetong-session is not executable\n' >&2
    exit 1
}

check_node() {
    local name=$1 major=$2 minor=$3 mode=$4 path=$rootfs/dev/$1
    [[ -c $path ]] || {
        printf 'rootfs is missing the %s character device\n' "$name" >&2
        exit 1
    }
    [[ $(stat -c '%t:%T' "$path") == "$(printf '%x:%x' "$major" "$minor")" ]] || {
        printf 'rootfs /dev/%s has the wrong device number\n' "$name" >&2
        exit 1
    }
    [[ $(stat -c '%a' "$path") == "$mode" ]] || {
        printf 'rootfs /dev/%s has mode %s, expected %s\n' \
            "$name" "$(stat -c '%a' "$path")" "$mode" >&2
        exit 1
    }
}

check_node console 5 1 600
check_node null 1 3 666
check_node zero 1 5 666
check_node random 1 8 666
check_node urandom 1 9 666

# The probe payload is optional, but once the enabled marker is 1 both
# bit-width executables must be present: a probe HAP must not boot with half a
# payload. build-rootfs.sh owns this directory; stage-product-media.sh copies
# it into the product rootfs unchanged.
probe_dir="$rootfs/usr/local/libexec/winetong-probe"
[[ -f $probe_dir/enabled ]] || {
    printf 'rootfs is missing %s\n' "${probe_dir#"$rootfs"}/enabled" >&2
    exit 1
}
probe_enabled=$(<"$probe_dir/enabled")
case $probe_enabled in
    0) ;;
    1)
        for probe in desktop-probe-x86_64.exe desktop-probe-i686.exe; do
            [[ -f $probe_dir/$probe ]] || {
                printf 'probe marker is enabled but %s is missing\n' "$probe" >&2
                exit 1
            }
        done
        ;;
    *)
        printf 'unexpected probe marker: %s\n' "$probe_enabled" >&2
        exit 1
        ;;
esac

disk_size_mib=$(<"$line_dir/../guest/disk-size-mib")
disk="$output/root.img"
ext4="$output/root.ext4"
archive="$output/winetong-ubuntu-amd64.img.gz"
rm -f -- "$archive" "$output/SHA256SUMS" "$output/partition-table.json" "$disk" "$ext4"

say "building a ${disk_size_mib} MiB GPT disk with one ext4 partition"
truncate -s "${disk_size_mib}M" "$disk"
printf 'label: gpt\nunit: sectors\n\nstart=2048, type=linux\n' |
    sfdisk --quiet --no-reread --no-tell-kernel "$disk"
sfdisk --json "$disk" > "$output/partition-table.json"
sectors=$(python3 -c 'import json,sys; print(json.load(sys.stdin)["partitiontable"]["partitions"][0]["size"])' \
    < "$output/partition-table.json")

say "mkfs.ext4 from $rootfs"
truncate -s "$((sectors * 512))" "$ext4"
sudo -n mkfs.ext4 -q -F -b 4096 -m 0 -L winetong -E nodiscard -d "$rootfs" "$ext4"
sudo -n e2fsck -fn "$ext4"
dd if="$ext4" of="$disk" bs=1M seek=1 conv=notrunc,sparse status=none
rm -f -- "$ext4"
sfdisk --verify "$disk"

say "compressing the disk"
gzip -n -c "$disk" > "$archive.tmp"
mv -f -- "$archive.tmp" "$archive"
rm -f -- "$disk"
(
    cd "$output"
    sha256sum winetong-ubuntu-amd64.img.gz > SHA256SUMS
)
say "wrote winetong-ubuntu-amd64.img.gz and SHA256SUMS"
