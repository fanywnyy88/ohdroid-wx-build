#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the Ulix Debian Xfce desktop HAP from fixed inputs.
#
# Usage:
#   bash ulix/scripts/build-desktop.sh WORK_ROOT KERNARIUM NDK VMLINUX KERNEL_CONTRACT \
#       VIRGL_PREFIX SLIRP_PREFIX SIGNING_JSON
#
# WORK_ROOT         Build root; worker, disk, stage and the HAP live here
# KERNARIUM         Pinned Kernarium git checkout
# NDK               HarmonyOS NDK root
# VMLINUX           Desktop kernel ELF built from ulix/kernel/desktop.tsv
# KERNEL_CONTRACT   Matching vmlinux.contract
# VIRGL_PREFIX      Venus-capable virglrenderer prefix
# SLIRP_PREFIX      libslirp prefix
# SIGNING_JSON      hvigor signingConfigs JSON (local file, never committed)
#
# Environment:
#   DEVECO_SDK_HOME   HarmonyOS SDK root (required by hvigor)
#   HVIGORW           hvigorw executable (default: hvigorw on PATH)
#   OHPM              ohpm executable (default: ohpm on PATH)
#   ULIX_STAGE_SOURCE head (default) or tree
#   ULIX_STAGE_PATCH  optional patch applied to the staged sources for a test HAP
#   ULIX_SKIP_WORKER  set to 1 to reuse WORK_ROOT/worker-gadget
#   ULIX_SKIP_DISK    set to 1 to reuse WORK_ROOT/debian-disk
#   ULIX_BUILD_APP    set to 1 to build the signed release APP (assembleApp)
#                     for AppGallery instead of the debug HAP
#
# The kernel is an input; build it first with:
#   bash kernel/mainline-6.18/build-disk-kernel.sh LINUX_TREE NDK WORK_ROOT/kernel \
#       ulix/kernel/desktop.tsv
# The script removes the worker, disk and staging directories it rebuilds, then
# asserts the execution backend, the bundle name, and the rawfiles in the HAP.
set -euo pipefail

if (( $# != 8 )); then
    printf 'usage: %s WORK_ROOT KERNARIUM NDK VMLINUX KERNEL_CONTRACT VIRGL_PREFIX SLIRP_PREFIX SIGNING_JSON\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
work=$(realpath -m -- "$1")
kernarium=$(realpath -- "$2")
ndk=$(realpath -- "$3")
vmlinux=$(realpath -- "$4")
contract=$(realpath -- "$5")
virgl=$(realpath -- "$6")
slirp=$(realpath -- "$7")
signing=$(realpath -- "$8")
ohpm_bin=${OHPM:-ohpm}
hvigorw_bin=${HVIGORW:-hvigorw}
stage_source=${ULIX_STAGE_SOURCE:-head}
stage_patch=
if [[ -n ${ULIX_STAGE_PATCH:-} ]]; then
    stage_patch=$(realpath -e -- "$ULIX_STAGE_PATCH")
    if [[ ! -f $stage_patch || ! -r $stage_patch ]]; then
        printf 'Diagnostic source patch is not a readable file: %s\n' "$stage_patch" >&2
        exit 1
    fi
fi
build_app=${ULIX_BUILD_APP:-0}
case $build_app in
    0 | 1) ;;
    *) printf 'ULIX_BUILD_APP must be 0 or 1\n' >&2; exit 2 ;;
esac

for file in "$vmlinux" "$contract" "$signing"; do
    [[ -f $file ]] || { printf 'Missing input: %s\n' "$file" >&2; exit 1; }
done
for directory in "$kernarium" "$ndk" "$virgl" "$slirp"; do
    [[ -d $directory ]] || { printf 'Missing input directory: %s\n' "$directory" >&2; exit 1; }
done
if [[ -z ${DEVECO_SDK_HOME:-} ]]; then
    printf 'DEVECO_SDK_HOME is required for hvigor\n' >&2
    exit 1
fi
command -v "$ohpm_bin" >/dev/null 2>&1 || { printf 'ohpm not found: %s\n' "$ohpm_bin" >&2; exit 1; }
command -v "$hvigorw_bin" >/dev/null 2>&1 || { printf 'hvigorw not found: %s\n' "$hvigorw_bin" >&2; exit 1; }

mkdir -p -- "$work"
worker="$work/worker-gadget/worker/libuml_shell_worker.so"
if [[ ${ULIX_SKIP_WORKER:-0} == 1 ]]; then
    [[ -f $worker ]] || { printf 'No worker to reuse: %s\n' "$worker" >&2; exit 1; }
else
    printf '[ulix] stage 1/4: gadget worker\n'
    rm -rf -- "$work/worker-gadget"
    bash "$root/ulix/scripts/build-gadget-worker.sh" "$kernarium" "$ndk" "$work/worker-gadget" \
        "$contract" "$virgl" "$slirp"
fi

disk="$work/debian-disk/ulix-debian.img.gz"
if [[ ${ULIX_SKIP_DISK:-0} == 1 ]]; then
    [[ -f $disk ]] || { printf 'No disk to reuse: %s\n' "$disk" >&2; exit 1; }
else
    printf '[ulix] stage 2/4: Debian root disk\n'
    rm -rf -- "$work/debian-disk"
    bash "$root/ulix/scripts/build-guest-disk.sh" "$work/debian-disk"
fi

printf '[ulix] stage 3/4: stage HAP sources\n'
rm -rf -- "$work/stage"
ULIX_STAGE_SOURCE="$stage_source" bash "$root/ulix/scripts/stage.sh" "$work/stage" \
    "$vmlinux" "$worker" "$disk"
if [[ -n $stage_patch ]]; then
    (
        cd -- "$work/stage"
        GIT_CEILING_DIRECTORIES="$work" git apply "$stage_patch"
        cp -- "$stage_patch" diagnostic-source.patch
        sha256sum diagnostic-source.patch >diagnostic-source.sha256
    )
fi
if [[ $(cat "$work/stage/ulix-execution.txt") != gadget ]]; then
    printf 'Staged execution backend is not gadget\n' >&2
    exit 1
fi
bundle=$(python3 -B - "$work/stage/ulix/AppScope/app.json5" <<'PY'
import json, sys
print(json.load(open(sys.argv[1]))["app"]["bundleName"])
PY
)
if [[ $bundle != app.hackeris.ulix ]]; then
    printf 'Unexpected staged bundle name: %s\n' "$bundle" >&2
    exit 1
fi

if [[ $build_app == 1 ]]; then
    printf '[ulix] stage 4/4: build and sign release APP\n'
else
    printf '[ulix] stage 4/4: build and sign HAP\n'
fi
(
    cd -- "$work/stage/ulix"
    "$ohpm_bin" install
)
if [[ $build_app == 1 ]]; then
    HVIGORW="$hvigorw_bin" node "$root/tools/build-signed.js" "$work/stage/ulix" "$signing" release
    mapfile -t app_candidates < <(find "$work/stage/ulix/build/outputs" -type f -name '*-all-signed.app' -print)
    (( ${#app_candidates[@]} == 1 )) || {
        printf 'expected exactly one all-signed APP, found %d\n' "${#app_candidates[@]}" >&2
        exit 1
    }
    app=${app_candidates[0]}
    [[ -s $app ]] || { printf 'signed APP missing: %s\n' "$app" >&2; exit 1; }
    # The rawfile and release assertions run on the inner HAP; the APP keeps
    # the HAP plus the release signing block AppGallery checks.
    hap="$work/ulix-inner.hap"
    python3 - "$app" "$hap" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as z:
    names = [name for name in z.namelist() if name.endswith('.hap')]
    if len(names) != 1:
        raise SystemExit('signed APP must carry exactly one HAP')
    with open(sys.argv[2], 'wb') as out:
        out.write(z.read(names[0]))
PY
    python3 - "$hap" <<'PY'
import json, sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as z:
    module = json.loads(z.read('module.json'))
app = module.get('app', {})
bundle = app.get('bundleName') or module.get('module', {}).get('bundleName')
if app.get('buildMode') != 'release' or app.get('debug') is not False:
    raise SystemExit('APP inner HAP is not a release build')
if bundle != 'app.hackeris.ulix':
    raise SystemExit(f'APP inner HAP names unexpected bundle {bundle!r}')
PY
    canonical="$work/ulix-release-signed.app"
    tmp_app="$work/.ulix-release-signed.app.$$"
    cp -- "$app" "$tmp_app"
    mv -f -- "$tmp_app" "$canonical"
else
    HVIGORW="$hvigorw_bin" node "$root/tools/build-signed.js" "$work/stage/ulix" "$signing"
    hap="$work/stage/ulix/entry/build/default/outputs/default/entry-default-signed.hap"
    [[ -f $hap ]] || { printf 'Missing HAP: %s\n' "$hap" >&2; exit 1; }
fi
# grep without -q reads the whole listing: -q exits at the match and the
# SIGPIPE fails the pipeline under pipefail even though the disk is present.
if ! unzip -l "$hap" | grep -F 'rawfile/ulix-debian.img.gz' >/dev/null; then
    printf 'HAP does not carry the Debian disk\n' >&2
    exit 1
fi
if [[ $build_app == 1 ]]; then
    rm -f -- "$hap"
    sha256sum "$canonical"
    printf '[ulix] APP %s\n' "$canonical"
else
    sha256sum "$hap"
    printf '[ulix] HAP %s\n' "$hap"
fi
