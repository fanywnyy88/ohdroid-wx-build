#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 2 || $# > 3 )) || [[ -n ${3:-} && $3 != --local-storage ]]; then
    printf 'usage: %s RELEASE_ARCHIVE NEW_MEDIA_DIR [--local-storage]\n' "$0" >&2
    exit 2
fi

project=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
archive=$(realpath -- "$1")
out=$(realpath -m -- "$2")
local_storage=${3:-}
fstab="$project/guest/openharmony/fstab.virt"
read -r expected release_name < "$project/guest/openharmony/archive.sha256"
actual=$(sha256sum < "$archive")
if [[ ${actual%% *} != "$expected" || -e $out || -L $out ]]; then
    printf 'Expected the pinned OpenHarmony release and a new media directory\n' >&2
    exit 1
fi

work=$(mktemp -d -- "$(dirname -- "$out")/.hongyun-media.XXXXXXXX")
trap 'rm -r -- "$work"' EXIT
images="${release_name%.tar.gz}/images"
tar -xzf "$archive" --warning=no-unknown-keyword --no-same-owner -C "$work" -- \
    "$images/ramdisk.img" "$images/system.img" "$images/vendor.img" \
    "$images/sys_prod.img" "$images/chip_prod.img" "$images/userdata.img"
images="$work/$images"

# Let AppSpawn accept the initial SceneBoard request before loading an Ark VM.
cp -- "$project/guest/openharmony/hongyun-appspawn.para" "$work/"
printf 'u:object_r:system_etc_file:s0\0' > "$work/system-etc-label"
(
    cd -- "$work"
    debugfs -w -f /dev/stdin "$images/system.img" <<'DEBUGFS'
write hongyun-appspawn.para /system/etc/param/hongyun-appspawn.para
set_inode_field /system/etc/param/hongyun-appspawn.para mode 0100500
ea_set -f system-etc-label /system/etc/param/hongyun-appspawn.para security.selinux
ea_get -f installed-appspawn-label /system/etc/param/hongyun-appspawn.para security.selinux
DEBUGFS
    debugfs -R 'cat /system/etc/param/hongyun-appspawn.para' "$images/system.img" | cmp -- hongyun-appspawn.para -
    cmp -- system-etc-label installed-appspawn-label
)

if [[ -n $local_storage ]]; then
    # Follow the LocalMount path used by AnyHarmonyOSNext/anyhmos_xiaomi_sheng
    # at commit 8095782bddbb9e9a74a4b5aaf9b9aef82c743ebb.
    # runtime/compat/graphics/apply-storage-local-v1.sh.
    python3 - "$images/system.img" <<'PY'
import os
import re
import subprocess
import sys

image = sys.argv[1]
path = "/etc/param/distributed_file.para"

def debugfs(command):
    return subprocess.check_output(["debugfs", "-R", command, image], stderr=subprocess.DEVNULL)

original = debugfs(f"cat {path}")
key = b"const.distributed_file_property.enabled="
if original.splitlines().count(key + b"true") != 1 or b"\n\n" not in original:
    sys.exit("Unexpected distributed-file capability in the pinned image")
# Keep the inode, size, extents, and SELinux label intact.
updated = original.replace(key + b"true\n", key + b"false\n", 1).replace(b"\n\n", b"\n", 1)
metadata = debugfs(f"stat {path}")
if b"Type: regular" not in metadata or not re.search(rb"Flags: 0x80000\b", metadata):
    sys.exit("Unsupported ext4 inode for distributed-file capability")
block_size = int(re.search(rb"Block size:\s*(\d+)", debugfs("stats"))[1])
block = int(debugfs(f"bmap {path} 0"))
if block <= 0 or not 0 < len(original) == len(updated) <= block_size:
    sys.exit("Unexpected ext4 layout for distributed-file capability")
with open(image, "r+b") as disk:
    disk.seek(block * block_size)
    if disk.read(len(original)) != original:
        sys.exit("Ext4 block bytes differ from the capability file")
    disk.seek(block * block_size)
    disk.write(updated)
    disk.flush()
    os.fsync(disk.fileno())
if debugfs(f"cat {path}") != updated or debugfs(f"stat {path}") != metadata:
    sys.exit("Failed to verify local storage capability and inode metadata")
PY
fi

cp -- "$fstab" "$work/fstab.virt"
debugfs -w -R 'rm /etc/fstab.virt' "$images/vendor.img"
(cd -- "$work" && debugfs -w -R 'write fstab.virt /etc/fstab.virt' "$images/vendor.img")
debugfs -R 'cat /etc/fstab.virt' "$images/vendor.img" | cmp -- "$fstab" -

system="$work/hongyun-system.img"
state="$work/state.img"
truncate -s 2562M -- "$system"
sfdisk "$system" <<'EOF'
label: gpt
label-id: 21d724d6-dc3c-5d2a-99ae-09e89f54a04a
unit: sectors

start=2048, size=4194304, name="system", uuid=1af067af-aa93-5820-af89-c684915efa55
start=4196352, size=1048576, name="vendor", uuid=89ef1044-9d87-5fd7-b026-ad57dbdc2a14
EOF
truncate -s 2178M -- "$state"
sfdisk "$state" <<'EOF'
label: gpt
label-id: 38d6d1c3-0629-5a1e-9dab-ef292d289ccf
unit: sectors

start=2048, size=131072, name="sys_prod", uuid=67cfe7a9-8767-5399-bc49-f8639778f228
start=133120, size=131072, name="chip_prod", uuid=8a8bbaa6-1225-56ea-85ea-11c6fc95dae8
start=264192, size=4194304, name="userdata", uuid=c6ba4331-49b6-5d62-a401-36b484bc52d3
EOF

copy_partition() {
    local name=$1 disk=$2 offset=$3 size=$4 type=$5
    local image="$images/$name.img"
    [[ $(stat -c %s -- "$image") == "$((size * 1024 * 1024))" ]]
    [[ $(blkid -p -s TYPE -o value "$image") == "$type" ]]
    dd if="$image" of="$disk" bs=1M seek="$offset" conv=notrunc,sparse status=none
}

copy_partition system "$system" 1 2048 ext4
copy_partition vendor "$system" 2049 512 ext4
copy_partition sys_prod "$state" 1 64 ext4
copy_partition chip_prod "$state" 65 64 ext4
copy_partition userdata "$state" 129 2048 f2fs
sfdisk --verify "$system"
sfdisk --verify "$state"
gzip -t "$images/ramdisk.img"
gzip -1nc -- "$state" > "$work/hongyun-state-seed.img.gz"
install -m 644 -- "$images/ramdisk.img" "$work/hongyun-initramfs.cpio.gz"

digest=$(sha256sum < "$system")
python3 - "$fstab" "${digest%% *}" "$(stat -c %s -- "$state")" "$local_storage" <<'PY' > "$work/hongyun-media.json"
import json
import pathlib
import sys

fstab, digest, size, local_storage = sys.argv[1:]
guest_args = [
    "rdinit=/init", "oemmode=rd", "buildvariant=eng", "developer_mode=1",
    "ohos.boot.hardware=virt", "sn=0023456789", "ip=dhcp",
    "default_boot_device=uml-blkdev.0,uml-blkdev.1",
]
for line in pathlib.Path(fstab).read_text().splitlines():
    fields = line.split()
    part = fields[0].rsplit("/", 1)[1]
    key = "data" if part == "userdata" else part
    guest_args.append(f"ohos.required_mount.{key}=" + "@".join(fields))
print(json.dumps(dict(systemSha256=digest, stateBytes=int(size), guestArgs=guest_args,
                      localStorage=bool(local_storage)), indent=2))
PY

mkdir -- "$out"
mv -- "$work"/hongyun-* "$out/"
