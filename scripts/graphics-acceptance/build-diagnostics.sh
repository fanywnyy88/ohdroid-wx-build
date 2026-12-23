#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the graphics diagnostic assemblies from an existing product build.
#
# Usage (repository root):
#   bash scripts/graphics-acceptance/build-diagnostics.sh \
#       --work-root DIR --ndk DIR --kernarium DIR \
#       --busybox FILE \
#       --slirp-prefix DIR --winetong-media DIR --mingw-bin DIR \
#       --ulix-signing FILE --winetong-signing FILE --sign-tool FILE
#
# WORK_ROOT is the product build root written by build-products.sh. The script
# reuses its kernels, workers, renderer prefix and network prefix. It writes:
#
#   diagnostics/arm64/disk/disk/wayland-probe.img.gz
#       GPT/ext4 1536 MiB disk: the pinned Debian Weston/Venus payload with the
#       probe init at /sbin/init, booted by the Ulix session.
#   diagnostics/artifacts/ulix-wayland-probe.hap
#       Ulix HAP that presents Weston and boots a separate diagnostic disk.
#   diagnostics/x86/media/winetong-ubuntu-amd64.img.gz
#       Copy of the product media rootfs with the PE32/PE32+ desktop probes and
#       the winetong-probe enabled marker.
#   diagnostics/artifacts/winetong-desktop-probe.hap
#       WineTong gadget HAP carrying that media.
#   diagnostics/manifest.tsv and diagnostics/differences.txt
#
# The product and diagnostic assemblies share the same kernels, workers and
# renderer. The diagnostic HAPs use test guest payloads and startup settings.
set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)

die() {
    printf '[graphics-diagnostics] error: %s\n' "$*" >&2
    exit 1
}

stage() {
    printf '[graphics-diagnostics] stage %s: %s\n' "$1" "$2"
}

run() {
    printf '[graphics-diagnostics] + %s\n' "$*"
    "$@"
}

work= ndk= kernarium= busybox= slirp_input= winetong_media= mingw_bin=
ulix_signing= winetong_signing= sign_tool=
while (( $# > 0 )); do
    case $1 in
        --work-root) work=$2; shift 2 ;;
        --ndk) ndk=$2; shift 2 ;;
        --kernarium) kernarium=$2; shift 2 ;;
        --busybox) busybox=$2; shift 2 ;;
        --slirp-prefix) slirp_input=$2; shift 2 ;;
        --winetong-media) winetong_media=$2; shift 2 ;;
        --mingw-bin) mingw_bin=$2; shift 2 ;;
        --ulix-signing) ulix_signing=$2; shift 2 ;;
        --winetong-signing) winetong_signing=$2; shift 2 ;;
        --sign-tool) sign_tool=$2; shift 2 ;;
        -h|--help) sed -n '3,40p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) die "unknown option: $1" ;;
    esac
done
for value in work ndk kernarium busybox winetong_media mingw_bin \
    ulix_signing winetong_signing sign_tool; do
    [[ -n ${!value} ]] || die "missing --${value//_/-}"
done

work=$(realpath -e -- "$work")
[[ -f $work/.graphics-acceptance-work ]] || die "not a product build root: $work"
[[ -n ${DEVECO_SDK_HOME:-} ]] || die 'DEVECO_SDK_HOME is required by hvigor'
for file in "$busybox" "$ulix_signing" "$winetong_signing" "$sign_tool"; do
    [[ -f $file ]] || die "missing input file: $file"
done
for directory in "$ndk" "$kernarium" "$winetong_media" "$mingw_bin"; do
    [[ -d $directory ]] || die "missing input directory: $directory"
done

diag="$work/diagnostics"
mkdir -p -- "$diag/arm64" "$diag/x86" "$diag/artifacts" "$diag/logs" "$diag/verify"

manifest="$diag/manifest.tsv"
printf 'kind\tname\tpath\tsha256\tsize\tdetails\n' >"$manifest"
relpath() {
    local path
    path=$(realpath -- "$1")
    if [[ $path == "$root"/* ]]; then
        printf '%s\n' "${path#"$root"/}"
    else
        printf '%s\n' "$path"
    fi
}
record_row() {
    local kind=$1 name=$2 path=$3 details=${4:-} sha size
    if [[ -d $path ]]; then
        sha='-'
        size='-'
    else
        sha=$(sha256sum -- "$path")
        size=$(stat -c %s -- "$path")
        sha=${sha%% *}
    fi
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$kind" "$name" "$(relpath "$path")" "$sha" "$size" "$details" >>"$manifest"
}
record_check() {
    printf '%s\t%s\t-\t-\t-\t%s\n' check "$1" "$2" >>"$manifest"
}

arm64_kernel="$work/kernel-arm64/vmlinux"
arm64_contract="$work/kernel-arm64/vmlinux.contract"
x86_kernel="$work/kernel-x86/vmlinux"
x86_contract="$work/kernel-x86/vmlinux.contract"
ulix_worker="$work/ulix/worker-gadget/worker/libuml_shell_worker.so"
wt_worker="$work/winetong-gadget-worker/worker/libuml_shell_worker.so"
virgl_prefix="$work/renderer/prefix"
slirp_prefix=${slirp_input:-"$work/network/prefix"}
[[ -d $slirp_prefix ]] || die "missing libslirp prefix: $slirp_prefix"
for file in "$arm64_kernel" "$arm64_contract" "$x86_kernel" "$x86_contract" \
    "$ulix_worker" "$wt_worker"; do
    [[ -f $file ]] || die "product build root is incomplete: $file"
done
for directory in "$virgl_prefix" "$slirp_prefix"; do
    [[ -d $directory ]] || die "product build root is incomplete: $directory"
done

probe_disk="$diag/arm64/disk/disk/wayland-probe.img.gz"
if [[ -f $probe_disk ]]; then
    stage 1/6 'ARM64 probe disk (reused)'
else
    stage 1/6 'ARM64 probe disk (Wayland, GL, Venus, mixed soak)'
    run bash "$root/tools/rootfs/wayland-probe/build-disk.sh" --mixed-soak "$busybox" \
        "$diag/arm64/disk"
fi
[[ -f $probe_disk ]] || die 'probe disk was not produced'
gzip -t "$probe_disk"
record_row diagnostic-media arm64-wayland-probe "$probe_disk" \
    "size_mib=1536 mode=mixed-soak"

stage 2/6 'ARM64 diagnostic HAP (Ulix disk-direct)'
ulix_probe_patch="$root/ulix/tests/wayland-diagnostic.patch"
mkdir -p -- "$diag/arm64/ulix/worker-gadget/worker" "$diag/arm64/ulix/debian-disk"
cp -- "$ulix_worker" "$diag/arm64/ulix/worker-gadget/worker/libuml_shell_worker.so"
cp -- "$probe_disk" "$diag/arm64/ulix/debian-disk/ulix-debian.img.gz"
run env ULIX_SKIP_WORKER=1 ULIX_SKIP_DISK=1 ULIX_STAGE_PATCH="$ulix_probe_patch" \
    bash "$root/ulix/scripts/build-desktop.sh" "$diag/arm64/ulix" "$kernarium" "$ndk" \
    "$arm64_kernel" "$arm64_contract" "$virgl_prefix" "$slirp_prefix" \
    "$ulix_signing"
ulix_diag_hap="$diag/arm64/ulix/stage/ulix/entry/build/default/outputs/default/entry-default-signed.hap"
[[ -f $ulix_diag_hap ]] || die 'Ulix diagnostic HAP was not produced'
cp -- "$ulix_diag_hap" "$diag/artifacts/ulix-wayland-probe.hap"
actual=$(unzip -p "$diag/artifacts/ulix-wayland-probe.hap" resources/rawfile/ulix-debian.img.gz | sha256sum)
actual=${actual%% *}
[[ $actual == "$(sha256sum "$probe_disk" | cut -d' ' -f1)" ]] ||
    die 'Ulix diagnostic HAP does not carry the probe disk'
record_check ulix-diagnostic-rawfile "sha256=$actual"
record_row diagnostic-source ulix-wayland-frontend "$ulix_probe_patch" \
    'disk=ulix-wayland-probe.img ready=UML_WAYLAND_WESTON_READY'
record_row diagnostic-product ulix-wayland-probe "$diag/artifacts/ulix-wayland-probe.hap" \
    "guest_slice=arm64 payload=mixed-soak"

stage 3/6 'PE32 and PE32+ probes (desktop and swapchain)'
mkdir -p -- "$diag/x86/probes"
for pair in x86_64:0x8664 i686:0x14c; do
    arch=${pair%%:*}
    machine=${pair##*:}
    exe="$diag/x86/probes/desktop-probe-$arch.exe"
    PATH="$mingw_bin:$PATH" "${arch}-w64-mingw32-clang" -O2 -s -std=c11 -Wall -Wextra \
        -Werror -municode -mwindows "$root/winetong/tests/desktop-probe.c" \
        -o "$exe" -luser32
    [[ -f $exe ]] || die "missing probe: $exe"
done
for bits in 32 64; do
    if [[ $bits == 32 ]]; then
        pe_cc=i686-w64-mingw32-clang
    else
        pe_cc=x86_64-w64-mingw32-clang
    fi
    PATH="$mingw_bin:$PATH" "$pe_cc" -O2 -s -std=c11 -Wall -Wextra -Werror \
        "$root/winetong/tests/d3d-swapchain-probe.c" \
        -o "$diag/x86/probes/swapchain$bits.exe" -ld3d9 -ld3d11 -luuid -luser32
done
python3 -B - "$diag/x86/probes/desktop-probe-x86_64.exe" 0x8664 \
    "$diag/x86/probes/desktop-probe-i686.exe" 0x14c \
    "$diag/x86/probes/swapchain64.exe" 0x8664 \
    "$diag/x86/probes/swapchain32.exe" 0x14c <<'PY'
import struct
import sys

for index in range(1, len(sys.argv), 2):
    path, expected = sys.argv[index], int(sys.argv[index + 1], 16)
    with open(path, 'rb') as image:
        data = image.read()
    assert data[:2] == b'MZ', f'{path} has no DOS header'
    offset = struct.unpack_from('<I', data, 60)[0]
    assert data[offset:offset + 4] == b'PE\0\0', f'{path} has no PE header'
    machine = struct.unpack_from('<H', data, offset + 4)[0]
    assert machine == expected, f'{path} machine {machine:#x}, expected {expected:#x}'
PY
strings "$diag/x86/probes/swapchain64.exe" |
    grep -F 'usage-d3d9-d3d10.0-d3d10.1-d3d11.0' >/dev/null ||
    die 'swapchain probe does not carry the four API selectors'
record_row diagnostic-payload desktop-probe-x86_64 "$diag/x86/probes/desktop-probe-x86_64.exe" \
    'PE32+ machine=0x8664'
record_row diagnostic-payload desktop-probe-i686 "$diag/x86/probes/desktop-probe-i686.exe" \
    'PE32 machine=0x14c'
record_row diagnostic-payload swapchain64 "$diag/x86/probes/swapchain64.exe" \
    'PE32+ machine=0x8664 api=d3d9,d3d10.0,d3d10.1,d3d11.0'
record_row diagnostic-payload swapchain32 "$diag/x86/probes/swapchain32.exe" \
    'PE32 machine=0x14c api=d3d9,d3d10.0,d3d10.1,d3d11.0'

winetong_diag_image="$diag/x86/media/winetong-ubuntu-amd64.img.gz"
if [[ -f $winetong_diag_image ]]; then
    stage 4/6 'WineTong diagnostic media (reused)'
else
    stage 4/6 'WineTong diagnostic media (product rootfs plus probes)'
    if [[ -d $diag/x86/media ]]; then
        sudo -n rm -rf -- "$diag/x86/media"
    fi
    mkdir -- "$diag/x86/media"
    sudo -n cp -a "$winetong_media/rootfs" "$diag/x86/media/rootfs" ||
        die 'cannot copy the product rootfs'
    probe_dir="$diag/x86/media/rootfs/usr/local/libexec/winetong-probe"
    sudo -n mkdir -p -- "$probe_dir"
    sudo -n install -m 0644 "$diag/x86/probes/desktop-probe-x86_64.exe" \
        "$diag/x86/probes/desktop-probe-i686.exe" "$probe_dir/"
    printf '1\n' | sudo -n tee "$probe_dir/enabled" >/dev/null
    swap_dir="$diag/x86/media/rootfs/usr/local/libexec/winetong-swapchain"
    sudo -n mkdir -p -- "$swap_dir"
    sudo -n install -m 0644 "$diag/x86/probes/swapchain32.exe" \
        "$diag/x86/probes/swapchain64.exe" "$swap_dir/"
    cp -- "$winetong_media/packages.tsv" "$diag/x86/media/packages.tsv"
    cp -- "$winetong_media/dxvk-release" "$diag/x86/media/dxvk-release"
    run bash "$root/winetong/scripts/pack-rootfs.sh" "$diag/x86/media/rootfs" "$diag/x86/media"
fi
[[ -f $winetong_diag_image ]] || die 'diagnostic media image was not produced'
record_row diagnostic-media winetong-desktop-probe "$winetong_diag_image" \
    'rootfs=product+desktop-probes'

stage 5/6 'WineTong diagnostic HAP (gadget, desktop probes)'
run env WINETONG_DESKTOP_PROBE=1 bash "$root/winetong/scripts/build-product.sh" \
    "$x86_kernel" "$wt_worker" "$diag/x86/media" "$winetong_signing"
cp -- "$root/.build/winetong/product-hap/entry-default-signed.hap" \
    "$diag/artifacts/winetong-desktop-probe.hap"
actual=$(unzip -p "$diag/artifacts/winetong-desktop-probe.hap" \
    resources/rawfile/winetong-ubuntu-amd64.img.gz | sha256sum)
actual=${actual%% *}
[[ $actual == "$(sha256sum "$winetong_diag_image" | cut -d' ' -f1)" ]] ||
    die 'WineTong diagnostic HAP does not carry the diagnostic media'
record_check winetong-diagnostic-rawfile "sha256=$actual"
record_row diagnostic-product winetong-desktop-probe \
    "$diag/artifacts/winetong-desktop-probe.hap" \
    'guest_slice=x86_64 engine=gadget probe=desktop'

stage 6/6 'signature checks and differences'
for pair in ulix-wayland-probe winetong-desktop-probe; do
    hap="$diag/artifacts/$pair.hap"
    mkdir -p -- "$diag/verify/$pair"
    java -jar "$sign_tool" verify-app -inFile "$hap" \
        -outCertChain "$diag/verify/$pair/chain.cer" \
        -outProfile "$diag/verify/$pair/profile.p7b" \
        >"$diag/verify/$pair/verify.log" 2>&1 ||
        die "signature verification failed for $pair"
    record_check "signature-$pair" 'hap-sign-tool verify-app'
done
sha256sum "$diag/artifacts/"*.hap >"$diag/SHA256SUMS"
{
    printf 'ulix-gadget product: Debian Xfce disk (ulix-debian.img.gz)\n'
    printf 'ulix-wayland-probe diagnostic: boots a fresh ulix-wayland-probe.img and attaches the display when Weston is ready\n'
    printf 'winetong-gadget product: product media, winetong-probe enabled=0, no probe executables\n'
    printf 'winetong-desktop-probe diagnostic: product rootfs plus desktop-probe-x86_64.exe/desktop-probe-i686.exe, enabled=1\n'
} >"$diag/differences.txt"
tail -n +2 "$manifest" >>"$work/manifest.tsv"
printf 'diagnostics=ok\n' >>"$work/build-record.txt"
printf '[graphics-diagnostics] artifacts:\n'
ls -l --time-style=+ "$diag/artifacts"
printf '[graphics-diagnostics] done\n'
