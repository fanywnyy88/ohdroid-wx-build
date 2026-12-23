# SPDX-License-Identifier: GPL-2.0-or-later

guest_disk_tools=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)

begin_guest_disk() {
    local profile=$1 directory=$2
    mkdir -- "$directory"
    output=$(realpath -- "$directory")
    work=$(mktemp -d "$output/.work.XXXXXX")
    root_cmd=()
    if [[ $profile != disk-poc && $EUID != 0 ]]; then
        root_cmd=(sudo -n)
    fi
    trap '"${root_cmd[@]}" rm -rf -- "$work"' EXIT
    rootfs="$work/root"
    "${root_cmd[@]}" install -d -m 0755 "$rootfs"
}

verify_rootfs_archive() {
    local base=$1 checksum=$2 expected
    expected=$(awk '{ print $1 }' "$checksum")
    printf '%s  %s\n' "$expected" "$base" | sha256sum -c -
}

install_alpine_rootfs() {
    local base=$1 checksum=$2
    verify_rootfs_archive "$base" "$checksum"
    "${root_cmd[@]}" tar --numeric-owner -xzpf "$base" -C "$rootfs"
}

record_alpine_disk_inputs() {
    awk -F ':' '/^P:/ {name=$2} /^V:/ {print name "\t" $2}' \
        "$rootfs/lib/apk/db/installed" | LC_ALL=C sort > "$output/alpine-packages.tsv"
    sha256sum "$1" > "$output/source.sha256"
}

install_apk_repository() {
    local source=$1 destination=$2 checksum=$3
    local keys=("$source"/*.rsa.pub) packages=("$source"/aarch64/*.apk)
    if (( ${#keys[@]} != 1 )) || [[ ! -f ${keys[0]} || ! -f ${packages[0]} ||
        ! -f "$source/aarch64/APKINDEX.tar.gz" ]]; then
        printf '%s\n' 'Expected a signed aarch64 APK repository and its public key' >&2
        exit 2
    fi
    "${root_cmd[@]}" install -d -m 0755 "$destination/aarch64"
    "${root_cmd[@]}" install -m 0644 "${keys[0]}" "$destination/"
    "${root_cmd[@]}" install -m 0644 "$source/aarch64/APKINDEX.tar.gz" "${packages[@]}" "$destination/aarch64/"
    sha256sum "${keys[0]}" "$source/aarch64/APKINDEX.tar.gz" "${packages[@]}" >"$checksum"
}

install_ubuntu_rootfs() {
    local base=$1 busybox=$2
    verify_rootfs_archive "$base" "$guest_disk_tools/ubuntu-base-arm64.sha256"
    printf '%s  %s\n' c833be48abfa16bc19c4966ec93e289ff1ce5d2f1476cad3a57bd105378cd15c "$busybox" | sha256sum -c -
    "${root_cmd[@]}" tar --numeric-owner -xzpf "$base" -C "$rootfs"
    ar p "$busybox" data.tar.xz | tar -xJOf - ./usr/bin/busybox > "$work/busybox"
    "${root_cmd[@]}" install -D -m 0755 "$work/busybox" "$rootfs/usr/local/libexec/uml/busybox"
}

enable_ubuntu_network() {
    "${root_cmd[@]}" install -D -m 0644 "$guest_disk_tools/ubuntu-network.network" \
        "$rootfs/etc/systemd/network/20-uml-ethernet.network"
    "${root_cmd[@]}" chroot "$rootfs" systemctl --root=/ enable systemd-networkd.service
    "${root_cmd[@]}" ln -sfn /run/systemd/resolve/stub-resolv.conf "$rootfs/etc/resolv.conf"
}

record_ubuntu_disk_inputs() {
    awk -F ': ' '/^Package: / { name = $2 } /^Version: / { print name "\t" $2 }' \
        "$rootfs/var/lib/dpkg/status" | LC_ALL=C sort > "$output/ubuntu-packages.tsv"
    sha256sum "$@" > "$output/source.sha256"
}

write_guest_disk() {
    local profile=$1 size_mib=$2 disk_id=$3 part_id=$4 fs_id=$5 format=${6:-raw} sectors
    local disk="$work/$profile.img" filesystem="$work/root.ext4"
    truncate -s "${size_mib}M" "$disk"
    printf 'label: gpt\nlabel-id: %s\nunit: sectors\n\nstart=2048, type=linux, uuid=%s\n' "$disk_id" "$part_id" |
        sfdisk --quiet --no-reread --no-tell-kernel "$disk"
    sfdisk --json "$disk" > "$work/partition-table.json"
    sectors=$(python3 - "$work/partition-table.json" <<'PY'
import json, sys
with open(sys.argv[1]) as f:
    table = json.load(f)['partitiontable']
partition, = table['partitions']
assert table['label'] == 'gpt' and table['sectorsize'] == 512 and partition['start'] == 2048
print(partition['size'])
PY
)
    if [[ $format == sparse ]]; then
        (
            loop=$("${root_cmd[@]}" losetup --find --show --offset 1048576 \
                --sizelimit "$((sectors * 512))" "$disk")
            trap '"${root_cmd[@]}" losetup -d "$loop"' EXIT
            "${root_cmd[@]}" mkfs.ext4 -q -F -b 4096 -m 0 -i 65536 -U "$fs_id" -L "$profile" \
                -E "lazy_itable_init=0,lazy_journal_init=0,hash_seed=$fs_id" -d "$rootfs" "$loop"
            "${root_cmd[@]}" e2fsck -fn "$loop"
        )
        python3 "$guest_disk_tools/sparse-disk.py" pack "$disk" "$output/$profile.img.gz"
    else
        truncate -s "$((sectors * 512))" "$filesystem"
        "${root_cmd[@]}" mkfs.ext4 -q -F -b 4096 -m 0 -U "$fs_id" -L "$profile" \
            -E "nodiscard,lazy_itable_init=0,lazy_journal_init=0,hash_seed=$fs_id" -d "$rootfs" "$filesystem"
        e2fsck -fn "$filesystem"
        dd if="$filesystem" of="$disk" bs=1M seek=1 conv=notrunc,sparse status=none
        gzip -n -c "$disk" > "$output/$profile.img.gz"
    fi
    sfdisk --verify "$disk"
    mv -- "$disk" "$output/$profile.img"
    sfdisk --json "$output/$profile.img" > "$output/partition-table.json"
    if [[ $format == sparse ]]; then
        (cd "$output" && sha256sum "$profile.img.gz" > SHA256SUMS)
    else
        (cd "$output" && sha256sum "$profile.img" "$profile.img.gz" > SHA256SUMS)
    fi
}
