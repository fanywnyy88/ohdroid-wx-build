#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the Ohdroid Android HAP from fixed inputs.
#
# Usage:
#   bash ohdroid/scripts/build-android.sh WORK_ROOT KERNARIUM NDK LINUX_TREE \
#       SLIRP_PREFIX ANDROID_ARCHIVE SIGNING_JSON
#
# WORK_ROOT       Build root; media, kernel, graphics prefix, worker, stage
#                 and the HAP live here
# KERNARIUM       Pinned Kernarium git checkout for the worker runtime and
#                 the virglrenderer patch chain
# NDK             HarmonyOS NDK root
# LINUX_TREE      Prepared OHOS Android kernel source (clean replay)
# SLIRP_PREFIX    libslirp prefix for the guest network backend
# ANDROID_ARCHIVE LineageOS 24 release tarball; the pin and its digest are in
#                 guest/android/archive.sha256
# SIGNING_JSON    hvigor signingConfigs JSON (local file, never committed)
#
# Environment:
#   DEVECO_SDK_HOME     HarmonyOS SDK root (required by hvigor)
#   HVIGORW             hvigorw executable (default: hvigorw on PATH)
#   OHPM                ohpm executable (default: ohpm on PATH)
#   OHDROID_STAGE_SOURCE head (default) or tree
#   OHDROID_ANDROID_IMAGE ohdroid (default) or upstream for the original r39 image
#   OHDROID_BRANDING_CONFIG override ohdroid/.local/android-branding.json
#   OHDROID_MICROG_APKS directory holding the two microG APKs pinned by
#                       guest/android/microg.env (local inputs, never committed)
#   OHDROID_AOT_ARTIFACT optional directory of the published r39 AOT artifact
#   OHDROID_SKIP_KERNEL set to 1 to reuse WORK_ROOT/android-kernel
#   OHDROID_SKIP_GRAPHICS set to 1 to reuse WORK_ROOT/graphics/prefix
#   OHDROID_SKIP_WORKER set to 1 to reuse WORK_ROOT/worker-build/worker
#   OHDROID_TRIM         wechat: trim the prepared system disk with
#                       guest/android/trim-<profile>.json before staging
#
# Ohdroid builds only the gadget worker. The image runs 32-bit user code in
# early-init, and the AArch64 JIT backend does not provide the AArch32 path.
#
# The kernel is built from LINUX_TREE with ohdroid/kernel/first-stage.tsv.
# The virglrenderer prefix is built under WORK_ROOT/graphics from the pinned
# sources and the Kernarium vrend chain: the image's EGL, Vulkan and
# gralloc HALs use Virtio-GPU 3D through Virgl and Venus, and its gralloc
# buffers are Virgl blobs backed by host shared memory. A 2D-only device
# makes SurfaceFlinger abort during boot.
# The stage embeds the verified system disk. The app provisions its
# read-only copy in its files directory before the first start.
set -euo pipefail

if (( $# != 7 )); then
    printf 'usage: %s WORK_ROOT KERNARIUM NDK LINUX_TREE SLIRP_PREFIX ANDROID_ARCHIVE SIGNING_JSON\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
work=$(realpath -m -- "$1")
kernarium=$(realpath -- "$2")
ndk=$(realpath -- "$3")
linux=$(realpath -- "$4")
slirp=$(realpath -- "$5")
archive=$(realpath -- "$6")
signing=$(realpath -- "$7")
virgl="$work/graphics/prefix"
ohpm_bin=${OHPM:-ohpm}
hvigorw_bin=${HVIGORW:-hvigorw}

branding=
case ${OHDROID_ANDROID_IMAGE:-ohdroid} in
    ohdroid)
        branding=${OHDROID_BRANDING_CONFIG:-"$root/ohdroid/.local/android-branding.json"}
        if [[ ! -f $branding || ! -r $branding ]]; then
            printf 'Missing Ohdroid branding config: %s\n' "$branding" >&2
            exit 1
        fi
        branding=$(realpath -- "$branding")
        ;;
    upstream) ;;
    *)
        printf 'OHDROID_ANDROID_IMAGE must be ohdroid or upstream\n' >&2
        exit 2
        ;;
esac

# WeChat-focused build: no microG/Magisk provisioning and no branding keys.
tools_config=${OHDROID_BRANDING_CONFIG:-}
# Optional WeChat preinstall: OHDROID_WECHAT_APK is the base APK and
# OHDROID_WECHAT_SPLITS is a colon-separated list of split APKs. Only the HAP
# rawfile changes; the system disk and the data seed stay untouched.
wechat_options=()
wechat_inputs=()
if [[ -n ${OHDROID_WECHAT_APK:-} ]]; then
    [[ -f $OHDROID_WECHAT_APK ]] ||
        { printf 'Missing WeChat APK: %s\n' "$OHDROID_WECHAT_APK" >&2; exit 1; }
    wechat_options+=(--wechat-apk "$OHDROID_WECHAT_APK")
    wechat_inputs+=("$OHDROID_WECHAT_APK")
    if [[ -n ${OHDROID_WECHAT_SPLITS:-} ]]; then
        IFS=: read -r -a wechat_splits <<< "$OHDROID_WECHAT_SPLITS"
        for split in "${wechat_splits[@]}"; do
            [[ -f $split ]] || { printf 'Missing WeChat split: %s\n' "$split" >&2; exit 1; }
            wechat_options+=(--wechat-split "$split")
            wechat_inputs+=("$split")
        done
    fi
fi
for file in "$archive" "$signing"; do
    [[ -f $file ]] || { printf 'Missing input: %s\n' "$file" >&2; exit 1; }
done
for directory in "$kernarium" "$ndk" "$linux" "$slirp"; do
    [[ -d $directory ]] || { printf 'Missing input directory: %s\n' "$directory" >&2; exit 1; }
done
[[ -n ${DEVECO_SDK_HOME:-} ]] || { printf 'DEVECO_SDK_HOME is required for hvigor\n' >&2; exit 1; }
command -v "$ohpm_bin" >/dev/null 2>&1 || { printf 'ohpm not found: %s\n' "$ohpm_bin" >&2; exit 1; }
command -v "$hvigorw_bin" >/dev/null 2>&1 || { printf 'hvigorw not found: %s\n' "$hvigorw_bin" >&2; exit 1; }

mkdir -p -- "$work"

printf '[ohdroid] stage 1/6: Android media\n'
# The media cache is keyed by every input prepare-media consumes: the pinned
# release, the Kernarium revision, the microG pin, the two APK bytes and the
# two generator scripts. A change to any of them must replace the prepared
# disk, the ramdisks and the provisioning files.
media_lock="$root/ohdroid/guest/android/archive.sha256"
media_stamp="$work/media/input.sha256"
stamp_input="$work/media-stamp.input"
{
    cat "$media_lock"
    cat "$root/kernel/mainline-6.18/kernarium.rev"
    for generator in media_layout.py prepare-media.py; do
        printf '%s %s\n' "$generator" \
            "$(sha256sum "$root/ohdroid/guest/android/$generator" | cut -d' ' -f1)"
    done
    if [[ -n ${OHDROID_TRIM:-} ]]; then
        for generator in prepare-trim.py "trim-${OHDROID_TRIM}.json"; do
            printf '%s %s\n' "$generator" \
                "$(sha256sum "$root/ohdroid/guest/android/$generator" | cut -d' ' -f1)"
        done
    fi
    if [[ -n ${OHDROID_WECHAT_APK:-} ]]; then
        sha256sum -- "${wechat_inputs[@]}" >> "$stamp_input"
    fi
} > "$stamp_input"
if [[ ! -s $work/media/android-system.img || ! -s $work/media/android-cmdline.txt ||
      ! -s $work/media/android-initramfs ||
      ! -f $media_stamp ]] || ! cmp -s "$stamp_input" "$media_stamp"; then
    rm -rf -- "$work/media"
    prepare_options=(--data-gib 4 --kernarium "$kernarium")
    [[ -n $tools_config ]] && prepare_options+=(--tools-config "$tools_config")
    prepare_options+=("${wechat_options[@]}")
    python3 -B "$root/ohdroid/guest/android/prepare-media.py" "$archive" "$work/media" \
        "${prepare_options[@]}"
    if [[ -n ${OHDROID_TRIM:-} ]]; then
        trim_python=(python3)
        if [[ $(id -u) -ne 0 ]]; then
            command -v sudo >/dev/null || { printf 'OHDROID_TRIM needs root or passwordless sudo\n' >&2; exit 1; }
            trim_python=(sudo -n -- env "PATH=$PATH" python3)
        fi
        trim_aapt2=()
        [[ -n ${OHDROID_AAPT2:-} ]] && trim_aapt2=(--aapt2 "$OHDROID_AAPT2")
        "${trim_python[@]}" -B "$root/ohdroid/guest/android/prepare-trim.py" \
            --profile "$root/ohdroid/guest/android/trim-${OHDROID_TRIM}.json" \
            --kernarium "$kernarium" "${trim_aapt2[@]}" "$work/media"
    fi
    cp -- "$stamp_input" "$media_stamp"
fi
rm -f -- "$stamp_input"
[[ -s $work/media/android-system.img ]] || { printf 'Missing Android system image\n' >&2; exit 1; }
[[ -s $work/media/android-initramfs ]] || { printf 'Missing Android initramfs\n' >&2; exit 1; }
[[ -s $work/media/android-data.img ]] || { printf 'Missing Android data seed\n' >&2; exit 1; }
if [[ ! -s $work/android-initramfs.cpio.gz || $work/media/android-initramfs -nt $work/android-initramfs.cpio.gz ]]; then
    gzip -n -c "$work/media/android-initramfs" > "$work/android-initramfs.cpio.gz"
fi
if [[ ! -s $work/android-data-seed.img.gz || $work/media/android-data.img -nt $work/android-data-seed.img.gz ]]; then
    gzip -n -c "$work/media/android-data.img" > "$work/android-data-seed.img.gz"
fi
system_img="$work/media/android-system.img"
snapshot_base=
branding_options=()
if [[ -n $branding ]]; then
    rm -rf -- "$work/branded-media"
    python3 -B "$root/ohdroid/guest/android/prepare-branding.py" \
        "$kernarium" "$work/media" "$work/branded-media" "$branding"
    system_img="$work/branded-media/android-system.img"
    snapshot_base="$work/branded-media/snapshot-base.sha256"
    branding_options=(--branded-media "$work/branded-media")
fi

printf '[ohdroid] stage 2/6: Android kernel\n'
if [[ ${OHDROID_SKIP_KERNEL:-0} == 1 ]]; then
    [[ -s $work/android-kernel/vmlinux && -s $work/android-kernel/vmlinux.contract ]] ||
        { printf 'No Android kernel to reuse under %s\n' "$work/android-kernel" >&2; exit 1; }
else
    rm -rf -- "$work/android-kernel"
    bash "$root/kernel/mainline-6.18/build-disk-kernel.sh" "$linux" "$ndk" "$work/android-kernel" \
        "$root/ohdroid/kernel/first-stage.tsv"
fi
contract="$work/android-kernel/vmlinux.contract"
# Enforce the Android product choices the upstream accepted kernel is built
# with. The later OHOS adjustments are the Wi-Fi transport (absent) and the
# host devices implemented by the worker.
for option in ANDROID_BINDER_IPC ANDROID_BINDERFS BRIDGE BRIDGE_NETFILTER EROFS_FS SECURITY_SELINUX \
    CGROUP_V1_ATTACH_SYS_NICE CPUSETS_V1 BLK_CGROUP BLK_DEV_WRITE_MOUNTED \
    VIRTIO_VSOCKETS SND_VIRTIO VIRTIO_VIDEO DRM_VIRTIO_GPU_STANDARD_FORMATS DMABUF_HEAPS \
    FUSE_PASSTHROUGH_ANDROID CGROUP_BPF PSI ZRAM WLAN CFG80211 VIRT_WIFI \
    CFG80211_CERTIFICATION_ONUS; do
    grep -Fqx "CONFIG_$option=y" "$work/android-kernel/.config" ||
        { printf 'Android kernel did not enable CONFIG_%s\n' "$option" >&2; exit 1; }
done
for option in MODULES HOSTFS SYSVIPC BPF_JIT CHECKPOINT_RESTORE POSIX_AUX_CLOCKS \
    UID_SYS_STATS NFS_FS XFS_FS BTRFS_FS CIFS RDS SECURITY_SMACK; do
    if grep -Fqx "CONFIG_$option=y" "$work/android-kernel/.config"; then
        printf 'Android kernel must not enable CONFIG_%s\n' "$option" >&2
        exit 1
    fi
done
# allnoconfig answers the visible prompts with n, so value options the Android
# product needs have to be asserted here. 64 KiB stacks match the release.
grep -Fqx 'CONFIG_KERNEL_STACK_ORDER=4' "$work/android-kernel/.config" ||
    { printf 'Android kernel does not use 64 KiB UML stacks\n' >&2; exit 1; }

printf '[ohdroid] stage 3/6: virglrenderer prefix\n'
if [[ ${OHDROID_SKIP_GRAPHICS:-0} == 1 ]]; then
    for file in "$virgl/lib/libvirglrenderer.a" "$virgl/lib/libepoxy.a" \
        "$virgl/include/virgl/virglrenderer.h"; do
        [[ -f $file ]] || { printf 'Virgl prefix is incomplete: %s\n' "$file" >&2; exit 1; }
    done
else
    rm -rf -- "$work/graphics"
    bash "$root/runtime/display/virgl-deps/build-virgl-deps.sh" --venus \
        --vrend-chain "$kernarium" "$ndk" "$work/graphics"
fi

printf '[ohdroid] stage 4/6: gadget worker\n'
aot_options=()
aot_binding=
if [[ -n ${OHDROID_AOT_ARTIFACT:-} ]]; then
    aot_artifact=$(realpath -- "$OHDROID_AOT_ARTIFACT")
    aot_binding="$work/aot-binding"
    python3 -B "$root/ohdroid/guest/android/prepare-aot.py" \
        "$kernarium" "$aot_artifact" "$work/media" "$aot_binding" "${branding_options[@]}"
    aot_options+=(--aot-blob="$aot_artifact/blob.bin")
fi
worker_root="$work/worker-build"
worker="$worker_root/worker/libuml_shell_worker.so"
if [[ ${OHDROID_SKIP_WORKER:-0} == 1 ]]; then
    [[ -f $worker ]] || { printf 'No worker to reuse: %s\n' "$worker" >&2; exit 1; }
else
    rm -rf -- "$worker_root"
    # The image runs armeabi-v7a code in early-init (boringssl self test)
    # and reboots when it fails. The kernel accepts a 32-bit ELF only when the
    # worker reports nonzero compat HWCAPs, which aarch32 provides.
    #
    # The image's graphics HALs are built for Kernarium's Virtio-GPU: EGL is
    # Mesa Virgl, Vulkan is Venus and gralloc is minigbm over the same device.
    # The worker therefore provides the Virgl device, not the 2D one.
    bash "$root/runtime/worker/build-worker.sh" "$kernarium" "$ndk" "$worker_root" "$contract" \
        --engine=gadget --renderer=venus --native-buffer-image \
        --feature=virtio-input --feature=system-keys --feature=touch --feature=vsock --feature=audio \
        --feature=battery \
        --feature=camera \
        --feature=aarch32 --feature=arm64-tbi --smp-cpus=2 \
        --virgl-prefix="$virgl" --slirp-prefix="$slirp" "${aot_options[@]}"
fi

printf '[ohdroid] stage 5/6: HAP sources\n'
rm -rf -- "$work/stage"
stage_provision=()
[[ -d $work/media/provision ]] && stage_provision=("$work/media/provision")
OHDROID_STAGE_SOURCE=${OHDROID_STAGE_SOURCE:-head} OHDROID_AOT_BINDING="$aot_binding" \
    OHDROID_SNAPSHOT_BASE="$snapshot_base" \
    bash "$root/ohdroid/scripts/stage.sh" "$work/stage" "$work/android-kernel/vmlinux" \
        "$worker" "$work/android-initramfs.cpio.gz" "$work/android-data-seed.img.gz" \
        "$work/media/android-cmdline.txt" "$system_img" "${stage_provision[@]}"

printf '[ohdroid] stage 6/6: HAP\n'
(cd "$work/stage/ohdroid" && "$ohpm_bin" install >/dev/null)
if [[ ${OHDROID_UNSIGNED:-0} == 1 ]]; then
    # Compile-only pass used before a debug profile exists for the bundle.
    (cd "$work/stage/ohdroid" &&
        "$hvigorw_bin" --mode module -p product=default -p buildMode=debug \
            assembleHap --no-daemon)
    hap="$work/stage/ohdroid/entry/build/default/outputs/default/entry-default-unsigned.hap"
else
    HVIGORW="$hvigorw_bin" node "$root/tools/build-signed.js" "$work/stage/ohdroid" "$signing"
    hap="$work/stage/ohdroid/entry/build/default/outputs/default/entry-default-signed.hap"
fi
[[ -s $hap ]] || { printf 'Missing signed HAP: %s\n' "$hap" >&2; exit 1; }
unzip -p "$hap" pack.info 2>/dev/null | grep -F 'com.yg.ohdroid' >/dev/null ||
    { printf 'HAP does not carry the Ohdroid bundle name\n' >&2; exit 1; }
python3 -B - "$hap" "$ndk/llvm/bin/llvm-readobj" <<'PY'
import hashlib
import json
import subprocess
import sys
import zipfile


def check_kernel_layout(image, readobj):
    # Inspect the packaged kernel even when the build reused a cached vmlinux.
    report = subprocess.check_output(
        [readobj, "--elf-output-style=JSON", "--program-headers", "-"], input=image)
    headers = next(iter(json.loads(report)[0].values()))["ProgramHeaders"]
    segments = [row["ProgramHeader"] for row in headers]
    loads = [p for p in segments if p["Type"]["Value"] == "PT_LOAD" and p["MemSize"]]
    first = min(loads, key=lambda p: p["VirtualAddress"])
    if first["Offset"] != 0 or first["Flags"]["RawFlags"] != 4 or not first["FileSize"]:
        sys.exit("HAP kernel is missing the read-only PT_LOAD covering the ELF headers")

    # Mirror seal_relro in runtime/loader/elf_image.c. LLD includes padding in
    # MemSize, but only FileSize bytes may be made read-only in writable loads.
    page = 4096
    relro = [p for p in segments if p["Type"]["Value"] == "PT_GNU_RELRO"]
    if len(relro) != 1 or not 0 < relro[0]["FileSize"] <= relro[0]["MemSize"]:
        sys.exit("HAP kernel has missing or invalid PT_GNU_RELRO")
    start = relro[0]["VirtualAddress"]
    end = start + relro[0]["FileSize"]
    page_start = start & -page
    page_end = (start + relro[0]["MemSize"] + page - 1) & -page
    for p in loads:
        if not p["Flags"]["RawFlags"] & 2:
            continue
        lo = max(page_start, p["VirtualAddress"])
        hi = min(page_end, p["VirtualAddress"] + p["MemSize"])
        if lo < hi and (lo < start or hi > end):
            sys.exit(f"HAP kernel RELRO pages overlap writable data in [{lo:#x}, {hi:#x})")


with zipfile.ZipFile(sys.argv[1]) as package:
    names = set(package.namelist())
    for entry in ("resources/rawfile/android-system.img",
                  "resources/rawfile/android-data-seed.img.gz",
                  "resources/rawfile/uml-android-initramfs.cpio.gz",
                  "libs/arm64-v8a/libuml_shell_worker.so",
                  "libs/arm64-v8a/libuml_kernel_image.so"):
        if entry not in names:
            sys.exit(f"HAP is missing {entry}")
    check_kernel_layout(package.read("libs/arm64-v8a/libuml_kernel_image.so"), sys.argv[2])
    manifest_entry = "resources/rawfile/provision/provision.json"
    if manifest_entry in names:
        manifest = json.loads(package.read(manifest_entry))
        if manifest.get("schema") != 2 or not str(manifest.get("bundle", "")).startswith("ohdroid-"):
            sys.exit("HAP provision manifest is malformed")
        for app in manifest.get("apps", []):
            if app.get("package") != "com.tencent.mm":
                sys.exit(f"HAP provision has unexpected package {app.get('package')}")
            files = [(app["apk"], app["sha256"])]
            files += [(split["apk"], split["sha256"]) for split in app.get("splits", [])]
            for name, expected in files:
                entry = f"resources/rawfile/provision/{name}"
                if entry not in names:
                    sys.exit(f"HAP is missing {entry}")
                digest = hashlib.sha256()
                with package.open(entry) as stream:
                    while True:
                        block = stream.read(1 << 20)
                        if not block:
                            break
                        digest.update(block)
                if digest.hexdigest() != expected:
                    sys.exit(f"HAP provision {name} sha256 mismatch")
        print("OHDROID_PROVISION_CHECK=pass")
print("OHDROID_PACKAGE_CHECK=pass")
PY
printf '[ohdroid] HAP %s\n' "$hap"
sha256sum "$hap"
printf '[ohdroid] System disk: %s\n' "$system_img"
