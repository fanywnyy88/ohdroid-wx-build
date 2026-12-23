#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# build-rootfs.sh — builds the WineTong Ubuntu amd64 root filesystem and packs
# it as the direct-root boot disk (GPT, first partition ext4).
#
# Usage (repo root):
#   bash winetong/guest/build-rootfs.sh UBUNTU_BASE_AMD64 NEW_OUTPUT_DIR [DESKTOP_PROBE_DIR]
#   bash winetong/guest/build-rootfs.sh --from BASE_MEDIA_DIR NEW_OUTPUT_DIR [DESKTOP_PROBE_DIR]
#
# The full path extracts the pinned Ubuntu Base tarball. The incremental path
# copies BASE_MEDIA_DIR/rootfs (checked against the disk entry in
# BASE_MEDIA_DIR/SHA256SUMS) and installs only the packages missing from
# guest/packages.txt. Neither path uses Kernarium or an initramfs; the kernel
# mounts the packed disk's first partition directly as root.
#
# NEW_OUTPUT_DIR receives:
#   rootfs/                       the prepared tree
#   winetong-ubuntu-amd64.img.gz  packed boot disk
#   SHA256SUMS                    disk archive only
#   partition-table.json          GPT description
#   packages.tsv, source.sha256   installed package inventory and source input
#   incremental-from*             baseline media path and manifest (incremental)
#   desktop-probes.sha256         probe input hashes (when probes are supplied)
#
# The environment variable WINETONG_KEEPALIVE_EXE installs the session
# keep-alive program at /usr/local/libexec/winetong/keep-alive.exe; wine-session
# anchors the explorer desktop on it when present (product media must set it,
# see scripts/stage-product-media.sh). WINETONG_AMD64_RUNNER selects a
# "<rootfs> <program> [args...]" wrapper for non-amd64 build machines.
set -euo pipefail

mode=full
if (( $# > 0 )) && [[ $1 == --from ]]; then
    mode=incremental
    shift
fi
if (( $# != 2 && $# != 3 )); then
    printf 'usage: %s UBUNTU_BASE_AMD64 NEW_OUTPUT_DIR [DESKTOP_PROBE_DIR]\n' "$0" >&2
    printf '   or: %s --from BASE_MEDIA_DIR NEW_OUTPUT_DIR [DESKTOP_PROBE_DIR]\n' "$0" >&2
    printf 'Incremental --from copies BASE_MEDIA_DIR/rootfs and installs only the packages\n' >&2
    printf 'missing from guest/packages.txt; the full path re-extracts the pinned base tarball.\n' >&2
    printf 'The environment variable WINETONG_KEEPALIVE_EXE installs the session keep-alive\n' >&2
    printf 'program at /usr/local/libexec/winetong/keep-alive.exe; wine-session anchors the\n' >&2
    printf 'explorer desktop on it when present (product media must set it, see\n' >&2
    printf 'scripts/stage-product-media.sh).\n' >&2
    exit 2
fi

guest=$(cd -- "$(dirname -- "$0")" && pwd -P)
scripts=$(cd -- "$guest/../scripts" && pwd -P)
if [[ $mode == incremental ]]; then
    from=$(realpath -- "$1")
    output=$(realpath -m -- "$2")
else
    base=$(realpath -- "$1")
    output=$(realpath -m -- "$2")
fi
runner=${WINETONG_AMD64_RUNNER:-$(command -v chroot)}
runner=$(realpath -- "$runner")
test -x "$runner"
keepalive=
if [[ -n ${WINETONG_KEEPALIVE_EXE:-} ]]; then
    keepalive=$(realpath -- "$WINETONG_KEEPALIVE_EXE")
    # The keep-alive runs as a PE32+ program inside the guest, so the file is
    # header-checked the same way the diagnostic probes are.
    python3 - "$keepalive" <<'PY'
from pathlib import Path
from struct import unpack
import sys

path = Path(sys.argv[1])
with path.open("rb") as image:
    dos = image.read(64)
    if len(dos) != 64 or dos[:2] != b"MZ":
        sys.exit(f"{path}: missing DOS header")
    image.seek(unpack("<I", dos[60:64])[0])
    header = image.read(26)
    if len(header) != 26 or header[:4] != b"PE\0\0" or (
        unpack("<H", header[4:6])[0], unpack("<H", header[24:26])[0]
    ) != (0x8664, 0x20B):
        sys.exit(f"{path}: unexpected PE machine or optional header")
PY
fi
probes=
if (( $# >= 3 )); then
    probes=$(realpath -- "$3")
    python3 - "$probes" <<'PY'
from pathlib import Path
from struct import unpack
import sys

directory = Path(sys.argv[1])
for name, machine, magic in (("x86_64", 0x8664, 0x20B), ("i686", 0x014C, 0x10B)):
    path = directory / f"desktop-probe-{name}.exe"
    with path.open("rb") as image:
        dos = image.read(64)
        if len(dos) != 64 or dos[:2] != b"MZ":
            sys.exit(f"{path}: missing DOS header")
        image.seek(unpack("<I", dos[60:64])[0])
        header = image.read(26)
        if len(header) != 26 or header[:4] != b"PE\0\0" or (
            unpack("<H", header[4:6])[0], unpack("<H", header[24:26])[0]
        ) != (machine, magic):
            sys.exit(f"{path}: unexpected PE machine or optional header")
PY
fi
if [[ $mode == incremental ]]; then
    # The baseline must be a complete build-rootfs.sh or staged product media
    # output. Only its rootfs, package inventory and disk checksum are inputs;
    # no initramfs or ramdisk directory is required.
    test -d "$from/rootfs"
    test -f "$from/packages.tsv"
    test -f "$from/SHA256SUMS"
    disk_name=winetong-ubuntu-amd64.img.gz
    disk_sum=$(awk -v name="$disk_name" '$2 == name { print $1 }' "$from/SHA256SUMS")
    if ! [[ $disk_sum =~ ^[0-9a-f]{64}$ ]]; then
        printf 'baseline SHA256SUMS has no usable %s entry: %s\n' \
            "$disk_name" "$from/SHA256SUMS" >&2
        exit 1
    fi
    printf '%s  %s\n' "$disk_sum" "$disk_name" | (cd "$from" && sha256sum -c -)
else
    printf '%s  %s\n' a496a960472ce474a59590b8987d3a1135d3cbef1991f3b1abe8cacfea8bf85a "$base" | sha256sum -c -
fi

mkdir -- "$output"
rootfs="$output/rootfs"
if [[ $mode == incremental ]]; then
    sudo -n cp -a --reflink=auto "$from/rootfs" "$rootfs"
else
    mkdir -- "$rootfs"
    sudo -n chown 0:0 "$rootfs"
    sudo -n tar --extract --gzip --numeric-owner --preserve-permissions -f "$base" -C "$rootfs"
fi
sudo -n install -m 0644 "$guest/ubuntu.sources" "$rootfs/etc/apt/sources.list.d/ubuntu.sources"
# Ubuntu Resolute ships Wine 10.0; the product uses the latest stable WineHQ
# release. The repository key is pinned by hash and guest/packages.txt pins
# the package version, so the media does not follow a moving repository.
winehq_key="$output/winehq.asc"
curl -fsSL --retry 3 https://dl.winehq.org/wine-builds/winehq.key -o "$winehq_key"
printf '%s  %s\n' d965d646defe94b3dfba6d5b4406900ac6c81065428bf9d9303ad7a72ee8d1b8 "$winehq_key" | sha256sum -c -
sudo -n install -D -m 0644 "$winehq_key" "$rootfs/etc/apt/keyrings/winehq.asc"
sudo -n install -m 0644 "$guest/winehq.sources" "$rootfs/etc/apt/sources.list.d/winehq.sources"
rm -f -- "$winehq_key"
if [[ -n $probes ]]; then
    sha256sum "$probes"/desktop-probe-{x86_64,i686}.exe > "$output/desktop-probes.sha256"
fi

ca=${WINETONG_BUILD_CA:-/etc/ssl/certs/ca-certificates.crt}
if [[ ! -r "$ca" && -r /etc/pki/tls/certs/ca-bundle.crt ]]; then
    ca=/etc/pki/tls/certs/ca-bundle.crt
fi
sudo -n install -D -m 0644 "$ca" "$rootfs/tmp/winetong-build-ca.crt"
sudo -n cp --dereference /etc/resolv.conf "$rootfs/etc/resolv.conf"
mapfile -t packages < "$guest/packages.txt"
sudo -n unshare --mount --propagation private --pid --fork sh -s -- "$rootfs" "$runner" "${packages[@]}" <<'SH'
set -eu
root=$1
runner=$2
shift 2
guest_run() { "$runner" "$root" "$@"; }
# The runner also needs procfs from the new PID namespace before entering the rootfs.
mount -t proc proc /proc
if [ "$(guest_run /usr/bin/dpkg --print-architecture)" != amd64 ]; then
    printf 'WineTong requires an amd64 build host or WINETONG_AMD64_RUNNER.\n' >&2
    exit 1
fi
mount -t proc proc "$root/proc"
mount -t tmpfs -o mode=0755 tmpfs "$root/dev"
mknod -m 666 "$root/dev/null" c 1 3
mknod -m 666 "$root/dev/zero" c 1 5
mknod -m 666 "$root/dev/random" c 1 8
mknod -m 666 "$root/dev/urandom" c 1 9
ln -s /proc/self/fd "$root/dev/fd"
printf '#!/bin/sh\nexit 101\n' > "$root/usr/sbin/policy-rc.d"
chmod 755 "$root/usr/sbin/policy-rc.d"
guest_run /usr/bin/apt-get -o Acquire::https::CaInfo=/tmp/winetong-build-ca.crt update
DEBIAN_FRONTEND=noninteractive guest_run /usr/bin/apt-get \
    -o Acquire::https::CaInfo=/tmp/winetong-build-ca.crt -o Dpkg::Use-Pty=0 --no-install-recommends -y install "$@"
# The increment path copies a baseline where the user already exists.
if ! guest_run /bin/sh -c 'id -u winetong >/dev/null 2>&1'; then
    guest_run /usr/sbin/useradd --uid 1000 --create-home --shell /bin/sh --groups video winetong
fi
guest_run /usr/sbin/usermod -a -G render winetong
test -z "$(guest_run /usr/bin/dpkg --audit)"
SH

sudo -n "$runner" "$rootfs" /usr/bin/dpkg-query -W -f='${Package}\t${Architecture}\t${Version}\n' |
    LC_ALL=C sort > "$output/packages.tsv"
if [[ $mode == incremental ]]; then
    # Source record for an incremental build: the verified baseline disk entry,
    # plus the baseline path and manifest for full provenance.
    printf '%s  %s\n' "$disk_sum" "incremental-baseline/winetong-ubuntu-amd64.img.gz" \
        > "$output/source.sha256"
    printf '%s\n' "$from" > "$output/incremental-from"
    cp -- "$from/SHA256SUMS" "$output/incremental-from.sha256"
else
    sha256sum "$base" > "$output/source.sha256"
fi
sudo -n rm -- "$rootfs/usr/sbin/policy-rc.d" "$rootfs/tmp/winetong-build-ca.crt"
sudo -n truncate -s 0 "$rootfs/etc/resolv.conf" "$rootfs/etc/machine-id"
# The archive files, the downloaded package lists and the two binary caches
# in /var/cache/apt (pkgcache.bin, srcpkgcache.bin) are build-time state. The
# caches hold about 110 MiB and describe lists this step deletes, so nothing
# in the running guest can use them.
sudo -n find "$rootfs/var/lib/apt/lists" "$rootfs/var/cache/apt" -type f -delete

# Guest payload at the paths init execs after the kernel mounts the disk as
# root. The source tree always wins over an incremental baseline.
sudo -n install -D -m 0755 "$guest/init" "$rootfs/usr/local/sbin/uml-init"
sudo -n install -D -m 0755 "$guest/wine-session" "$rootfs/usr/local/libexec/winetong-session"
sudo -n install -D -m 0644 "$guest/weston.ini" "$rootfs/etc/winetong/weston.ini"
probe_dir="$rootfs/usr/local/libexec/winetong-probe"
sudo -n install -d -m 0755 "$probe_dir"
# The probe marker belongs to every boot; the executables are a diagnostic
# input. Drop stale executables when this build carries no probe directory.
sudo -n rm -f -- "$probe_dir"/desktop-probe-x86_64.exe "$probe_dir"/desktop-probe-i686.exe
if [[ -n $probes ]]; then
    printf '1\n' > "$output/probe-enabled"
    sudo -n install -m 0644 "$probes"/desktop-probe-{x86_64,i686}.exe "$probe_dir/"
else
    printf '0\n' > "$output/probe-enabled"
fi
sudo -n install -m 0644 "$output/probe-enabled" "$probe_dir/enabled"
rm -f -- "$output/probe-enabled"
if [[ -n $keepalive ]]; then
    # Not gated by probe-enabled: the session keep-alive belongs to every
    # product boot, while the probe marker stays a diagnostic switch.
    sudo -n install -D -m 0755 "$keepalive" "$rootfs/usr/local/libexec/winetong/keep-alive.exe"
else
    sudo -n rm -f -- "$rootfs/usr/local/libexec/winetong/keep-alive.exe"
fi

# Static device nodes for the kernel's console open and early userspace. init
# mounts devtmpfs over /dev once it runs, so these nodes are not duplicated by
# devtmpfs. Recreate them on an incremental baseline to keep the mode and
# device numbers exact.
sudo -n install -d -m 0755 "$rootfs/dev"
sudo -n rm -f -- "$rootfs/dev/console" "$rootfs/dev/null" "$rootfs/dev/zero" \
    "$rootfs/dev/random" "$rootfs/dev/urandom"
while read -r name major minor mode; do
    sudo -n mknod -m "$mode" "$rootfs/dev/$name" c "$major" "$minor"
done <<'EOF'
console 5 1 600
null 1 3 666
zero 1 5 666
random 1 8 666
urandom 1 9 666
EOF

bash "$scripts/pack-rootfs.sh" "$rootfs" "$output"
