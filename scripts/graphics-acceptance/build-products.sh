#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the graphics M1 product set from fixed inputs.
#
# Usage (repository root):
#   bash scripts/graphics-acceptance/build-products.sh \
#       --work-root DIR --ndk DIR --kernarium DIR \
#       --arm64-linux DIR (--x86-linux DIR | --linux-checkout DIR) \
#       --winetong-media DIR --winetong-math DIR [--winetong-fex DIR --with-fex] \
#       --ulix-signing FILE --winetong-signing FILE --sign-tool FILE
#
# WORK_ROOT receives every intermediate and the final artifacts. The script
# deletes and recreates it; a directory without the .graphics-acceptance-work marker
# is refused, so a mistyped path cannot be erased.
#
# Inputs:
#   NDK                HarmonyOS NDK root (build/cmake/ohos.toolchain.cmake)
#   KERNARIUM          Kernarium git checkout at kernel/mainline-6.18/kernarium.rev
#   ARM64_LINUX        Prepared AArch64 Linux checkout for ulix/kernel/desktop.tsv
#   X86_LINUX          Prepared x86 Linux checkout for winetong/kernel/desktop.tsv
#   LINUX_CHECKOUT     Prepared AArch64 Linux checkout; when given,
#                      prepare-x86-source.sh replays the x86 tree inside
#                      WORK_ROOT and X86_LINUX is not used
#   SLIRP_PREFIX       Optional prebuilt libslirp prefix; when omitted the
#                      prefix is rebuilt with runtime/kernarium/build-network-deps.sh
#   NETWORK_SUBPROJECTS Optional directory with the extracted GLib wrap
#                      subprojects (pcre2, proxy-libintl); used only when the
#                      libslirp prefix is rebuilt and GitHub downloads are not
#                      available
#   WINETONG_MEDIA     Product media directory (rootfs, packages.tsv, image, DXVK)
#   WINETONG_MATH      SoftFloat/Cephes prefix for the x86 workers
#   WINETONG_FEX       FEXCore root produced by runtime/kernarium/build-x86-fex.sh;
#                      used only with --with-fex
#   ULIX_SIGNING       Ulix hvigor signingConfigs JSON (local, never printed)
#   WINETONG_SIGNING   WineTong hvigor signingConfigs JSON (local, never printed)
#   WINETONG_FEX_SIGNING Optional FEX signing config with the writable-code
#                      permission; defaults to WINETONG_SIGNING
#   SIGN_TOOL          hap-sign-tool.jar used to verify the HAPs
#
# Options:
#   --with-fex         also build the WineTong FEX worker and HAP. The FEX
#                      package needs a signing profile with the writable-code
#                      permission; without this option only the two gadget
#                      products are built.
#
# Environment:
#   DEVECO_SDK_HOME    HarmonyOS SDK root (required by hvigor)
#   HVIGORW, OHPM      DevEco command-line wrappers (default: PATH)
#
# Outputs under WORK_ROOT:
#   artifacts/ulix-gadget.hap, artifacts/winetong-gadget.hap,
#   artifacts/winetong-fex.hap
#   artifacts/ulix-debian.img.gz, artifacts/winetong-ubuntu-amd64.img.gz
#   manifest.tsv       one row per recorded product, input, kernel, worker,
#                      media and check; sha256 and size per file
#   build-record.txt   git revision, input revisions and check results
#   SHA256SUMS         hashes of the three HAPs and two media images
#
# The chain is destructive by design: WORK_ROOT is rebuilt from zero on every
# run so a green run proves the inputs and the entry scripts, not cached state.
set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)

usage() {
    awk 'NR == 1 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"
}

die() {
    printf '[graphics-acceptance] error: %s\n' "$*" >&2
    exit 1
}

stage() {
    printf '[graphics-acceptance] stage %s: %s\n' "$1" "$2"
}

run() {
    printf '[graphics-acceptance] + %s\n' "$*"
    "$@"
}

work= ndk= kernarium= arm64_linux= x86_linux= linux_checkout=
slirp_input= network_subprojects= winetong_media= winetong_math= winetong_fex= ulix_signing= winetong_signing= winetong_fex_signing= sign_tool=
with_fex=0

while (( $# > 0 )); do
    case $1 in
        --work-root) work=$2; shift 2 ;;
        --ndk) ndk=$2; shift 2 ;;
        --kernarium) kernarium=$2; shift 2 ;;
        --arm64-linux) arm64_linux=$2; shift 2 ;;
        --x86-linux) x86_linux=$2; shift 2 ;;
        --linux-checkout) linux_checkout=$2; shift 2 ;;
        --slirp-prefix) slirp_input=$2; shift 2 ;;
        --network-subprojects) network_subprojects=$2; shift 2 ;;
        --winetong-media) winetong_media=$2; shift 2 ;;
        --winetong-math) winetong_math=$2; shift 2 ;;
        --winetong-fex) winetong_fex=$2; shift 2 ;;
        --winetong-fex-signing) winetong_fex_signing=$2; shift 2 ;;
        --with-fex) with_fex=1; shift ;;
        --ulix-signing) ulix_signing=$2; shift 2 ;;
        --winetong-signing) winetong_signing=$2; shift 2 ;;
        --sign-tool) sign_tool=$2; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; die "unknown option: $1" ;;
    esac
done

for value in work ndk kernarium arm64_linux \
    winetong_media winetong_math ulix_signing winetong_signing sign_tool; do
    [[ -n ${!value} ]] || { usage >&2; die "missing --${value//_/-}"; }
done
if (( with_fex )); then
    [[ -n $winetong_fex ]] || { usage >&2; die 'missing --winetong-fex'; }
    [[ -n $winetong_fex_signing ]] || winetong_fex_signing=$winetong_signing
    [[ -f $winetong_fex_signing ]] ||
        die "missing FEX signing config: $winetong_fex_signing"
fi
[[ -n $x86_linux || -n $linux_checkout ]] ||
    { usage >&2; die 'missing --x86-linux or --linux-checkout'; }
[[ -z $x86_linux || -z $linux_checkout ]] ||
    die 'use --x86-linux or --linux-checkout, not both'

[[ -n ${DEVECO_SDK_HOME:-} ]] || die 'DEVECO_SDK_HOME is required by hvigor'
[[ -d $ndk ]] || die "missing NDK: $ndk"
[[ -d $kernarium ]] || die "missing Kernarium checkout: $kernarium"
[[ -d $arm64_linux ]] || die "missing AArch64 Linux checkout: $arm64_linux"
if [[ -n $x86_linux ]]; then
    [[ -d $x86_linux ]] || die "missing x86 Linux checkout: $x86_linux"
fi
if [[ -n $linux_checkout ]]; then
    [[ -d $linux_checkout ]] || die "missing Linux checkout: $linux_checkout"
fi
for file in "$ulix_signing" "$winetong_signing" "$sign_tool"; do
    [[ -f $file ]] || die "missing input file: $file"
done
for directory in "$winetong_media" "$winetong_math"; do
    [[ -d $directory ]] || die "missing input directory: $directory"
done
if (( with_fex )); then
    [[ -d $winetong_fex ]] || die "missing input directory: $winetong_fex"
fi
if [[ -n $network_subprojects ]]; then
    network_subprojects=$(realpath -e -- "$network_subprojects") ||
        die "missing network subproject cache: $network_subprojects"
    [[ -d $network_subprojects ]] ||
        die "missing network subproject cache: $network_subprojects"
fi

work=$(realpath -m -- "$work")
[[ $work != / ]] || die 'refusing to use / as the work root'
[[ $root != "$work" && $root != "$work"/* ]] || die 'work root contains the source tree'
if [[ -e $work ]]; then
    [[ -f $work/.graphics-acceptance-work ]] ||
        die "refusing to delete $work: no .graphics-acceptance-work marker"
    rm -rf -- "$work"
fi
mkdir -p -- "$work/artifacts" "$work/logs" "$work/verify"
printf 'graphics-acceptance\n' >"$work/.graphics-acceptance-work"

revision=$(git -C "$root" rev-parse HEAD)
# The acceptance tooling may be uncommitted while it is being iterated on.
# It is recorded by hash, and none of it is staged into a product HAP.
[[ -z $(git -C "$root" status --porcelain -- . \
    ':(exclude)scripts/graphics-acceptance' \
    ':(exclude)tools/rootfs/wayland-probe/build-disk.sh' \
    ':(exclude)runtime/kernarium/build-network-deps.sh') ]] ||
    die "source tree is not clean at $revision"
kernarium_revision=$(cat "$root/kernel/mainline-6.18/kernarium.rev")
[[ $(git -C "$kernarium" rev-parse HEAD) == "$kernarium_revision" ]] ||
    die "Kernarium checkout is not at $kernarium_revision"
[[ -z $(git -C "$kernarium" status --porcelain) ]] ||
    die 'Kernarium checkout is not clean'
x86_tree=$(awk -F '\t' '$1 == "tree" {print $2}' "$root/kernel/mainline-6.18/x86_64/series.tsv")
if [[ -n $x86_linux ]]; then
    [[ $(git -C "$x86_linux" rev-parse 'HEAD^{tree}') == "$x86_tree" ]] ||
        die "x86 tree does not match kernel/mainline-6.18/x86_64/series.tsv"
    [[ -z $(git -C "$x86_linux" status --porcelain) ]] ||
        die 'x86 Linux checkout is not clean'
fi
[[ -z $(git -C "$arm64_linux" status --porcelain) ]] ||
    die 'AArch64 Linux checkout is not clean'

manifest="$work/manifest.tsv"
record="$work/build-record.txt"
printf 'kind\tname\tpath\tsha256\tsize\tdetails\n' >"$manifest"
{
    printf 'revision=%s\n' "$revision"
    printf 'driver=scripts/graphics-acceptance/build-products.sh sha256=%s\n' \
        "$(sha256sum "$root/scripts/graphics-acceptance/build-products.sh" | cut -d' ' -f1)"
    printf 'network-deps-script_sha256=%s\n' \
        "$(sha256sum "$root/runtime/kernarium/build-network-deps.sh" | cut -d' ' -f1)"
    printf 'kernarium_revision=%s\n' "$kernarium_revision"
    printf 'ndk=%s\n' "$(realpath -- "$ndk")"
    printf 'dev_eco_sdk=%s\n' "$(realpath -- "$DEVECO_SDK_HOME")"
    printf 'arm64_linux_head=%s\n' "$(git -C "$arm64_linux" rev-parse HEAD)"
    if [[ -n $x86_linux ]]; then
        printf 'x86_linux_head=%s\n' "$(git -C "$x86_linux" rev-parse HEAD)"
    fi
    printf 'x86_tree=%s\n' "$x86_tree"
    printf 'winetong_media=%s\n' "$(realpath -- "$winetong_media")"
} >"$record"

relpath() {
    local path
    path=$(realpath -- "$1")
    if [[ $path == "$root" ]]; then
        printf '.\n'
    elif [[ $path == "$root"/* ]]; then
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

stage 0/9 'fixed inputs'
record_row input kernarium "$kernarium" "revision=$kernarium_revision"
record_row input arm64-linux "$arm64_linux" "head=$(git -C "$arm64_linux" rev-parse HEAD)"
if [[ -n $x86_linux ]]; then
    record_row input x86-linux "$x86_linux" "head=$(git -C "$x86_linux" rev-parse HEAD)"
else
    record_row input linux-checkout "$linux_checkout" \
        "head=$(git -C "$linux_checkout" rev-parse HEAD)"
fi
record_row input winetong-media "$winetong_media" \
    "release=$(cat "$winetong_media/dxvk-release" 2>/dev/null || true)"
record_row input winetong-math "$winetong_math"
if (( with_fex )); then
    record_row input winetong-fex "$winetong_fex"
fi
if [[ -n $network_subprojects ]]; then
    record_row input network-subprojects "$network_subprojects"
fi

stage 1/9 'shared renderer prefix (venus, vrend chain)'
run bash "$root/runtime/display/virgl-deps/build-virgl-deps.sh" --venus --vrend-chain \
    "$kernarium" "$ndk" "$work/renderer"
virgl_prefix="$work/renderer/prefix"
[[ -f $virgl_prefix/lib/libvirglrenderer.a ]] ||
    die 'renderer prefix does not carry libvirglrenderer.a'
[[ -f $virgl_prefix/include/virgl/virglrenderer.h ]] ||
    die 'renderer prefix does not carry virglrenderer.h'
renderer_series=$(sha256sum "$work/renderer/kernarium-series/series.txt")
record_row renderer virglrenderer "$virgl_prefix" \
    "series_sha256=${renderer_series%% *}"

stage 2/9 'shared network prefix (libslirp)'
if [[ -n $slirp_input ]]; then
    slirp_prefix=$(realpath -e -- "$slirp_input") ||
        die "missing libslirp prefix: $slirp_input"
    source_note=prebuilt
else
    meson_version=$(meson --version 2>/dev/null) ||
        die 'meson is required for the network prefix'
    python3 - "$meson_version" <<'PY' ||
import sys
parts = tuple(int(part) for part in sys.argv[1].split('.')[:2])
raise SystemExit(0 if parts >= (1, 4) else 1)
PY
        die "Meson >= 1.4 is required for GLib, found $meson_version"
    if [[ -n $network_subprojects ]]; then
        run env UML_NETWORK_SUBPROJECTS="$network_subprojects" \
            bash "$root/runtime/kernarium/build-network-deps.sh" "$kernarium" "$ndk" \
            "$work/network"
    else
        run bash "$root/runtime/kernarium/build-network-deps.sh" "$kernarium" "$ndk" \
            "$work/network"
    fi
    slirp_prefix="$work/network/prefix"
    source_note=rebuilt
fi
[[ -f $slirp_prefix/lib/libslirp.a ]] || die 'network prefix does not carry libslirp.a'
[[ -f $slirp_prefix/include/slirp/libslirp.h ]] ||
    die 'network prefix does not carry libslirp.h'
record_row renderer network-prefix "$slirp_prefix" \
    "slirp=$(sha256sum "$slirp_prefix/lib/libslirp.a" | cut -d' ' -f1) source=$source_note"

stage 3/9 'AArch64 kernel (ulix desktop profile)'
run bash "$root/kernel/mainline-6.18/build-disk-kernel.sh" "$arm64_linux" "$ndk" \
    "$work/kernel-arm64" "$root/ulix/kernel/desktop.tsv"
arm64_kernel="$work/kernel-arm64/vmlinux"
arm64_contract="$work/kernel-arm64/vmlinux.contract"
[[ -f $arm64_kernel && -f $arm64_contract ]] || die 'AArch64 kernel output is incomplete'
record_row kernel arm64 "$arm64_kernel" "guest_slice=arm64"
record_row contract arm64 "$arm64_contract"

if [[ -n $linux_checkout ]]; then
    stage 3b/9 'replay the x86 kernel source tree'
    git -C "$linux_checkout" worktree prune
    run bash "$root/kernel/mainline-6.18/prepare-x86-source.sh" "$kernarium" \
        "$linux_checkout" "$work/linux-x86"
    x86_linux="$work/linux-x86"
    [[ $(git -C "$x86_linux" rev-parse 'HEAD^{tree}') == "$x86_tree" ]] ||
        die 'replayed x86 tree does not match kernel/mainline-6.18/x86_64/series.tsv'
    [[ -z $(git -C "$x86_linux" status --porcelain) ]] ||
        die 'replayed x86 tree is not clean'
    record_row input x86-linux "$x86_linux" \
        "head=$(git -C "$x86_linux" rev-parse HEAD) replayed=1"
fi

stage 4/9 'AMD64 kernel (winetong desktop profile)'
run bash "$root/kernel/mainline-6.18/build-disk-kernel.sh" "$x86_linux" "$ndk" \
    "$work/kernel-x86" "$root/winetong/kernel/desktop.tsv"
x86_kernel="$work/kernel-x86/vmlinux"
x86_contract="$work/kernel-x86/vmlinux.contract"
[[ -f $x86_kernel && -f $x86_contract ]] || die 'AMD64 kernel output is incomplete'
record_row kernel x86 "$x86_kernel" "guest_slice=x86_64"
record_row contract x86 "$x86_contract"

stage 5/9 'Ulix gadget product (worker, Debian disk, signed HAP)'
run bash "$root/ulix/scripts/build-desktop.sh" "$work/ulix" "$kernarium" "$ndk" \
    "$arm64_kernel" "$arm64_contract" "$virgl_prefix" "$slirp_prefix" \
    "$ulix_signing"
ulix_worker="$work/ulix/worker-gadget/worker/libuml_shell_worker.so"
ulix_disk="$work/ulix/debian-disk/ulix-debian.img.gz"
ulix_hap="$work/ulix/stage/ulix/entry/build/default/outputs/default/entry-default-signed.hap"
for file in "$ulix_worker" "$ulix_disk" "$ulix_hap"; do
    [[ -f $file ]] || die "missing Ulix artifact: $file"
done
cp -- "$ulix_hap" "$work/artifacts/ulix-gadget.hap"
cp -- "$ulix_disk" "$work/artifacts/ulix-debian.img.gz"
record_row worker ulix-gadget "$ulix_worker"
record_row media ulix-debian "$work/artifacts/ulix-debian.img.gz"
record_row product ulix-gadget "$work/artifacts/ulix-gadget.hap" \
    "guest_slice=arm64 source_revision=$revision"

stage 6/9 'WineTong gadget product (worker, signed HAP)'
run bash "$root/winetong/scripts/build-worker.sh" "$kernarium" "$ndk" \
    "$work/winetong-gadget-worker" "$x86_contract" "$virgl_prefix" "$slirp_prefix" \
    "$winetong_math" gadget
wt_gadget_worker="$work/winetong-gadget-worker/worker/libuml_shell_worker.so"
[[ -f $wt_gadget_worker ]] || die 'missing WineTong gadget worker'
run bash "$root/winetong/scripts/build-product.sh" "$x86_kernel" "$wt_gadget_worker" \
    "$winetong_media" "$winetong_signing"
cp -- "$root/.build/winetong/product-hap/entry-default-signed.hap" \
    "$work/artifacts/winetong-gadget.hap"
record_row worker winetong-gadget "$wt_gadget_worker"
record_row product winetong-gadget "$work/artifacts/winetong-gadget.hap" \
    "guest_slice=x86_64 engine=gadget source_revision=$revision"

cp -- "$winetong_media/winetong-ubuntu-amd64.img.gz" \
    "$work/artifacts/winetong-ubuntu-amd64.img.gz"
record_row media winetong-ubuntu "$work/artifacts/winetong-ubuntu-amd64.img.gz" \
    "release=$(cat "$winetong_media/dxvk-release" 2>/dev/null || true)"

if (( with_fex )); then
    stage 7/9 'WineTong FEX product (worker, signed HAP)'
    run bash "$root/winetong/scripts/build-worker.sh" "$kernarium" "$ndk" \
        "$work/winetong-fex-worker" "$x86_contract" "$virgl_prefix" "$slirp_prefix" \
        "$winetong_math" fex "--fex-root=$winetong_fex"
    wt_fex_worker="$work/winetong-fex-worker/worker/libuml_shell_worker.so"
    [[ -f $wt_fex_worker ]] || die 'missing WineTong FEX worker'
    run bash "$root/winetong/scripts/build-product.sh" "$x86_kernel" "$wt_fex_worker" \
        "$winetong_media" "$winetong_fex_signing"
    cp -- "$root/.build/winetong/product-hap/entry-default-signed.hap" \
        "$work/artifacts/winetong-fex.hap"
    record_row worker winetong-fex "$wt_fex_worker"
    record_row product winetong-fex "$work/artifacts/winetong-fex.hap" \
        "guest_slice=x86_64 engine=fex source_revision=$revision"
else
    stage 7/9 'WineTong FEX product (skipped)'
    record_check fex-skipped 'FEX and JIT are out of the current scope'
fi

stage 8/9 'pairing, ELF, HAP and DXVK checks'
readelf_bin=${READELF:-readelf}
check_pair() {
    local name=$1 kernel=$2 worker=$3 guest=$4
    printf '[graphics-acceptance] pairing %s (%s)\n' "$name" "$guest"
    bash "$root/kernel/mainline-6.18/check-shell-pair.sh" "$kernel" "$worker" \
        "--guest=$guest" --renderer=venus --native-buffer-image
    record_check "pair-$name" "guest=$guest renderer=venus native-buffer-image"
}

check_machine() {
    local name=$1 image=$2 machine=$3
    if ! "$readelf_bin" -Wh "$image" | grep -q "Machine:.*$machine"; then
        die "$name is not $machine"
    fi
    record_check "elf-$name" "machine=$machine"
}

check_pair ulix "$arm64_kernel" "$ulix_worker" arm64
check_pair winetong-gadget "$x86_kernel" "$wt_gadget_worker" x86_64
check_machine arm64-kernel "$arm64_kernel" AArch64
check_machine x86-kernel "$x86_kernel" AArch64
check_machine ulix-worker "$ulix_worker" AArch64
check_machine winetong-gadget-worker "$wt_gadget_worker" AArch64
if (( with_fex )); then
    check_pair winetong-fex "$x86_kernel" "$wt_fex_worker" x86_64
    check_machine winetong-fex-worker "$wt_fex_worker" AArch64
fi

check_rawfile() {
    local hap=$1 member=$2 expected=$3
    if ! unzip -l "$hap" | grep -F "rawfile/$member" >/dev/null; then
        die "$hap does not carry rawfile/$member"
    fi
    local actual
    actual=$(unzip -p "$hap" "resources/rawfile/$member" | sha256sum)
    actual=${actual%% *}
    [[ $actual == "$expected" ]] ||
        die "$hap rawfile/$member does not match the built image"
    record_check "rawfile-$member" "sha256=$actual"
}

check_rawfile "$work/artifacts/ulix-gadget.hap" ulix-debian.img.gz \
    "$(sha256sum "$work/artifacts/ulix-debian.img.gz" | cut -d' ' -f1)"
check_rawfile "$work/artifacts/winetong-gadget.hap" winetong-ubuntu-amd64.img.gz \
    "$(sha256sum "$work/artifacts/winetong-ubuntu-amd64.img.gz" | cut -d' ' -f1)"
if (( with_fex )); then
    check_rawfile "$work/artifacts/winetong-fex.hap" winetong-ubuntu-amd64.img.gz \
        "$(sha256sum "$work/artifacts/winetong-ubuntu-amd64.img.gz" | cut -d' ' -f1)"
fi

dxvk_root="$winetong_media/rootfs/usr/local/libexec/winetong-dxvk"
[[ -d $dxvk_root ]] || die 'media does not carry the DXVK runtime'
(
    cd -- "$dxvk_root"
    sha256sum -c "$root/winetong/graphics/dxvk/release-2.6.2.sha256"
) >"$work/logs/dxvk-check.log"
record_check dxvk-2.6.2 "eight DLL hashes match the release lock"

products=(ulix-gadget winetong-gadget)
if (( with_fex )); then
    products+=(winetong-fex)
fi
for pair in "${products[@]}"; do
    hap="$work/artifacts/$pair.hap"
    mkdir -p -- "$work/verify/$pair"
    java -jar "$sign_tool" verify-app -inFile "$hap" \
        -outCertChain "$work/verify/$pair/chain.cer" \
        -outProfile "$work/verify/$pair/profile.p7b" \
        >"$work/verify/$pair/verify.log" 2>&1 ||
        die "signature verification failed for $pair"
    record_check "signature-$pair" 'hap-sign-tool verify-app'
done

stage 9/9 'manifest'
sha256sum "$work/artifacts/"*.hap "$work/artifacts/"*.img.gz >"$work/SHA256SUMS"
{
    printf 'checks=ok\n'
    printf 'products=%s\n' "${#products[@]}"
    printf 'diagnostics=pending\n'
} >>"$record"
printf '[graphics-acceptance] products:\n'
ls -l --time-style=+ "$work/artifacts"
printf '[graphics-acceptance] manifest %s\n' "$(relpath "$manifest")"
printf '[graphics-acceptance] done\n'
