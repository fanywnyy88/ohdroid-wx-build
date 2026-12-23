#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if [[ $# != 2 && $# != 3 && $# != 4 && $# != 5 ]]; then
    printf 'usage: %s disk-poc NEW_OUTPUT_DIR\n       %s ubuntu NEW_OUTPUT_DIR UBUNTU_BASE_TARBALL BUSYBOX_DEB\n       %s {ubuntu-system|ubuntu-network|ubuntu-compat} NEW_OUTPUT_DIR UBUNTU_BASE_TARBALL BUSYBOX_DEB DEB_CACHE\n' "$0" "$0" "$0" >&2
    exit 2
fi

source_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
source "$source_dir/guest-disk.sh"
profile=$1
begin_guest_disk "$profile" "$2"

case "$profile:$#" in
    disk-poc:2)
        size_mib=64
        disk_id=20198cef-2380-46cd-8206-d29238ba2580
        part_id=15cbc7f4-fc67-4cf9-b12a-e09c103ef587
        fs_id=e26333f0-6d81-43df-8e1c-946fb31cec56
        printf 'UML disk probe\n' > "$rootfs/uml-disk-probe.txt"
        ;;
    ubuntu:4|ubuntu-system:5|ubuntu-network:5|ubuntu-compat:5)
        base=$(realpath -- "$3")
        busybox=$(realpath -- "$4")
        install_ubuntu_rootfs "$base" "$busybox"
        if [[ $profile == ubuntu ]]; then
            size_mib=256
            disk_id=d88bab92-9400-4df2-b23a-5a9afc983ef7
            part_id=9799059e-c1a7-4a9f-a88b-9c94c3040506
            fs_id=89fb9c63-c878-4df9-8e90-fbd7b56b9809
            "${root_cmd[@]}" install -D -m 0755 "$source_dir/ubuntu-init" "$rootfs/usr/local/sbin/uml-init"
        else
            size_mib=512
            disk_id=311723bb-7acd-447b-b4e1-a8edd3207d93
            part_id=a87515aa-fb26-4b81-8684-a5cdf5b2867e
            fs_id=0e8af155-4314-40d0-951f-ab3bc2bb7157
            bash "$source_dir/install-ubuntu-system.sh" "$rootfs" "$5"
            if [[ $profile == ubuntu-network || $profile == ubuntu-compat ]]; then
                disk_id=e3ec5e04-595f-40bc-8838-083b6a42f730
                part_id=69d30eeb-533e-4cec-8d46-6b693cac741f
                fs_id=b5db0591-f5ba-4ac3-9118-1a0b607f23bc
                enable_ubuntu_network
            fi
            if [[ $profile == ubuntu-compat ]]; then
                size_mib=$(cat "$source_dir/compat/ubuntu-disk-mib")
                disk_id=3072caa4-3ab6-404b-a25c-8f19ce4e06a6
                part_id=b2f884af-0f09-497d-bcba-320bf3404b25
                fs_id=8db61cb1-ba62-485c-800d-795d655b2152
            fi
        fi
        record_ubuntu_disk_inputs "$base" "$busybox"
        ;;
    *) printf 'unknown profile or missing inputs: %s\n' "$profile" >&2; exit 2 ;;
esac

write_guest_disk "$profile" "$size_mib" "$disk_id" "$part_id" "$fs_id"
