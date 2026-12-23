#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# build-product.sh — standard entry for the WineTong product build flow.
#
# Retention policy, one rule: every successful build overwrites the previous
# HAP at the canonical path .build/winetong/product-hap/entry-default-signed.hap.
# Build intermediates never accumulate: the stage directory is born-deletable
# and is deleted on success. On failure the stage directory is kept for
# debugging and the script exits non-zero with the real error (no swallowing,
# `set -euo pipefail`).
#
# Usage (repo root):
#   bash winetong/scripts/build-product.sh VMLINUX WORKER_SO MEDIA_DIR [SIGNING_JSON]
#
# Arguments mirror winetong/scripts/stage.sh inputs; SIGNING_JSON may be
# omitted and given through WINETONG_SIGNING_JSON instead. Signing material
# paths are inputs only: never hardcoded here, never printed.
#
# Environment passed through to the underlying steps:
#   READELF                 stage.sh ELF checks (non-x86_64 build machines pass
#                           the NDK llvm-readelf; default: readelf)
#   UML_OHOS_HOSTFS_PROBE=1 diagnostic probe build; the probe assertion then
#                           expects the enabled marker to be 1
#   WINETONG_DESKTOP_PROBE=1 diagnostic HAP carrying the PE32+/PE32 desktop
#                           probes packed into the media rootfs; the probe
#                           assertion then requires both executables and the
#                           enabled marker there
#   WINETONG_REQUIRE_DXVK    default 1: the HAP must carry the DXVK 2.6.2
#                           profile. Set 0 only for a WineD3D-only build.
#   WINETONG_STAGE_SOURCE    head (default) stages the App sources from Git
#                           HEAD; tree stages tracked and untracked working-
#                           tree files, for a device test of changes that
#                           are not committed yet. Not for a product build.
#   WINETONG_BUILD_APP=1    build a release APP with assembleApp instead of a
#                           debug HAP; the signing config must carry the
#                           release profile and certificate chain.
#   HVIGORW, PATH           hvigorw, ohpm and node must be resolvable;
#                           DEVECO_SDK_HOME and friends pass through untouched
#
# Start-of-run self-heal: every product-stage-* directory under
# .build/winetong/ that contains a source-revision.txt and is not the
# in-flight one (PID-suffixed name product-stage-auto.$$, so two concurrent
# builds never share a stage) is deleted — zero generation retention,
# rebuild is `git checkout <rev> + stage.sh`. Stage directories without
# source-revision.txt (e.g. preserved device-log evidence) stay. The stage
# of a crashed run still carries the file, so the next run prunes it under
# the same rule.
#
# Never touched, regardless of anything above: media-resize-probe
# (incremental media baseline), product-media-*, kernel* (incl.
# product-kernel-*), linux, usr, host-tools, signing material directories,
# hap-artifacts/ (holds only pending HAPs already scheduled for device
# sessions; they are consumed and deleted outside this script), pad-baseline,
# m1-acceptance-kit, m1-device-records. Nothing outside .build/winetong/ is
# modified — other trees (e.g. .build/android-graphics) await separate owner
# adjudication.

set -euo pipefail

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
work="$root/.build/winetong"
# In-flight stage name carries this run's PID: two concurrent builds (two
# agents, two terminals) must never share a stage. The start-of-run
# self-heal still reclaims the stage of a crashed run — it keeps
# source-revision.txt, so the prune glob reaches it too.
stage_name="product-stage-auto.$$"
stage="$work/$stage_name"
product_hap_dir="$work/product-hap"
product_app_dir="$work/product-app"

usage() {
    awk 'NR == 1 { next } /^#/ { sub(/^# ?/, ""); print; next } { exit }' "$0"
}

say() {
    printf '[build-product] %s\n' "$*"
}

stage_hint() {
    if [[ -d "$stage" ]]; then
        printf '[build-product] stage kept for debugging: %s\n' "$stage" >&2
        printf '[build-product] the next run deletes it under the retention policy\n' >&2
    fi
    exit "${1:-1}"
}

trap 'status=$?; printf "[build-product] FAILED (status %d)\n" "$status" >&2; stage_hint "$status"' ERR

die() {
    printf '[build-product] ERROR: %s\n' "$*" >&2
    stage_hint 1
}

# Protected names inside .build/winetong. Prune candidates are checked
# against this list before any deletion; the stage pattern already avoids
# them, the list keeps the invariant explicit and fail-safe.
is_protected() {
    case $1 in
        media-resize-probe | product-media-* | kernel* | linux | usr | \
        host-tools | product-signing-* | product-kernel-* | agc-* | \
        hap-artifacts | product-hap | pad-baseline | m1-acceptance-kit | \
        m1-device-records | m1-device-records/* | product-stage-m1t12-device-logs)
            return 0 ;;
        *) return 1 ;;
    esac
}

heal_stage_generations() {
    local skip=$1 dir rev
    for dir in "$work"/product-stage-*; do
        [[ -d "$dir" ]] || continue
        dir=$(realpath -- "$dir")
        [[ "$dir" == "$skip" ]] && continue
        is_protected "${dir##*/}" && continue
        if [[ -f "$dir/source-revision.txt" ]]; then
            rev=$(<"$dir/source-revision.txt")
            rm -rf -- "$dir"
            say "pruned stage generation ${dir##*/} (revision ${rev:0:12}; rebuild = git checkout + stage.sh)"
        fi
    done
}

if (( $# )) && [[ "$1" == -* ]]; then
    case $1 in
        -h | --help) usage; exit 0 ;;
        --) shift ;;
        *) printf 'unknown option: %s\n' "$1" >&2; usage >&2; exit 2 ;;
    esac
fi

if (( $# < 3 || $# > 4 )); then
    printf 'usage: %s VMLINUX WORKER_SO MEDIA_DIR [SIGNING_JSON]\n' "$0" >&2
    printf 'run with -h for the full interface\n' >&2
    exit 2
fi
kernel=$(realpath -e -- "$1") || die "kernel vmlinux not found: $1"
worker=$(realpath -e -- "$2") || die "worker .so not found: $2"
media=$(realpath -e -- "$3") || die "media dir not found: $3"
signing=${4:-${WINETONG_SIGNING_JSON:-}}
[[ -n "$signing" ]] || die "signing config missing: pass SIGNING_JSON or set WINETONG_SIGNING_JSON"
signing=$(realpath -e -- "$signing") || die "signing config not found: $signing"
[[ -f "$media/SHA256SUMS" ]] || die "media dir has no SHA256SUMS: $media"

command -v node >/dev/null || die "node not on PATH"
command -v "${OHPM:-ohpm}" >/dev/null || die "ohpm not on PATH (or set OHPM)"
if [[ -z "${HVIGORW:-}" ]]; then
    command -v hvigorw >/dev/null || die "hvigorw not resolvable: set HVIGORW or extend PATH"
fi

probe_expect=0
desktop_probe_expect=0
if [[ "${UML_OHOS_HOSTFS_PROBE:-0}" == 1 ]]; then
    probe_expect=1
fi
if [[ "${WINETONG_DESKTOP_PROBE:-0}" == 1 ]]; then
    probe_expect=1
    desktop_probe_expect=1
fi
require_dxvk=${WINETONG_REQUIRE_DXVK:-1}
case $require_dxvk in
    0 | 1) ;;
    *) die "WINETONG_REQUIRE_DXVK must be 0 or 1" ;;
esac
build_app=${WINETONG_BUILD_APP:-0}
case $build_app in
    0 | 1) ;;
    *) die "WINETONG_BUILD_APP must be 0 or 1" ;;
esac

say "self-heal: no completed stage generation survives this run"
rm -rf -- "$stage"
heal_stage_generations "$stage"

head_rev=$(git -C "$root" rev-parse --short HEAD)
say "stage from HEAD ($head_rev) into ${stage#"$root"/}"
READELF="${READELF:-readelf}" \
    bash "$root/winetong/scripts/stage.sh" "$stage" "$kernel" "$worker" "$media"

say "ohpm install --all"
if (cd "$stage/winetong" && NODE_OPTIONS="${NODE_OPTIONS:+$NODE_OPTIONS }--experimental-require-module" \
    "${OHPM:-ohpm}" install --all); then
    say "ohpm install rc=0"
else
    printf '[build-product] ohpm install failed\n' >&2
    stage_hint 1
fi

if [[ $build_app == 1 ]]; then
    say "signed release APP build (build-signed.js release; signing config passed, not printed)"
    node "$root/tools/build-signed.js" "$stage/winetong" "$signing" release
    [[ -d "$stage/winetong/build/outputs" ]] || die "hvigor produced no APP output directory"
    # appWithSignedPkg emits four slots: unsigned, signed, all-unsigned and
    # all-signed. The all-signed APP is the one whose inner HAP is signed too.
    mapfile -t app_candidates < <(find "$stage/winetong/build/outputs" -type f -name '*-all-signed.app' -print)
    (( ${#app_candidates[@]} == 1 )) || die "expected exactly one all-signed APP, found ${#app_candidates[@]}"
    app=${app_candidates[0]}
    [[ -s "$app" ]] || die "signed APP missing after build: $app"
    hap="$stage/product-inner.hap"
    python3 - "$app" "$hap" <<'PY'
import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as z:
    names = [name for name in z.namelist() if name.endswith('.hap')]
    if len(names) != 1:
        raise SystemExit('signed APP must carry exactly one HAP')
    with open(sys.argv[2], 'wb') as out:
        out.write(z.read(names[0]))
PY
    [[ -s "$hap" ]] || die "cannot extract the HAP from $app"
    expect_release=1
else
    say "signed hvigor build (build-signed.js; signing config passed, not printed)"
    node "$root/tools/build-signed.js" "$stage/winetong" "$signing"

    hap="$stage/winetong/entry/build/default/outputs/default/entry-default-signed.hap"
    [[ -s "$hap" ]] || die "signed HAP missing after build: $hap"
    expect_release=0
fi

say "package assertions"
engine=$(<"$stage/x86-engine.txt")
case $engine in
    gadget | fex) say "x86-engine=$engine (stage x86-engine.txt)" ;;
    *) die "unexpected x86-engine: $engine" ;;
esac
# The build manifest must carry the same worker input tag stage.sh derived
# (worker directory name without the shared product-worker- prefix).
worker_tag=$(basename -- "$(dirname -- "$worker")")
worker_tag=${worker_tag#product-worker-}
JIT_PERMISSION=$(python3 -B "$root/runtime/worker/add-jit-permission.py" --print)
export JIT_PERMISSION
python3 - "$hap" "$media" "$probe_expect" "$desktop_probe_expect" "$engine" "$worker_tag" \
    "$stage/winetong-build.json" "${WINETONG_D3D_RENDERERS:-0}" \
    "$root/winetong/graphics/dxvk/release-2.6.2.sha256" "$require_dxvk" "$expect_release" <<'PY'
import json, hashlib, mmap, os, re, struct, sys, zipfile

(hap, media, expect_probe, expect_desktop_probe, engine, worker_tag, stage_manifest_path,
 d3d_renderers, dxvk_manifest, require_dxvk, expect_release) = sys.argv[1:]
expect_probe = expect_probe == '1'
expect_desktop_probe = expect_desktop_probe == '1'
require_dxvk = require_dxvk == '1'
expect_release = expect_release == '1'
BUNDLE = 'app.hackeris.winetong'
JIT_PERMISSION = os.environ['JIT_PERMISSION']
LIBS = {'libc++_shared.so', 'libwinetong_session.so', 'libuml_kernel_image.so', 'libuml_shell_worker.so'}
DISK = 'winetong-ubuntu-amd64.img.gz'
INITRAMFS_ENTRY = 'resources/rawfile/winetong-initramfs.cpio.gz'
MANIFEST = 'resources/rawfile/winetong-build.json'
FIELDS = ['engine', 'ubuntu_series', 'media_sha256_16', 'worker']

def ok(msg):
    print(f'[build-product] assertion pass: {msg}')

def bad(msg):
    print(f'[build-product] assertion FAIL: {msg}', file=sys.stderr)
    sys.exit(1)

z = zipfile.ZipFile(hap)
pack = json.loads(z.read('pack.info'))
bundle = pack.get('summary', {}).get('app', {}).get('bundleName')
bundle == BUNDLE or bad(f'bundleName is {bundle!r}, expected {BUNDLE}')
ok(f'bundleName={bundle}')

devices = set()
for mod in pack.get('summary', {}).get('modules', []):
    devices.update(mod.get('deviceType', []))
devices == {'phone', 'tablet', '2in1'} or bad(f'deviceTypes are {sorted(devices)}')
ok('deviceTypes phone/tablet/2in1')

module_json = json.loads(z.read('module.json'))
module = module_json['module']
if expect_release:
    app_info = module_json.get('app', {})
    app_info.get('buildMode') == 'release' or bad(
        f'module buildMode is {app_info.get("buildMode")!r}, expected release')
    app_info.get('debug') is False or bad(
        f'module debug is {app_info.get("debug")!r}, expected false')
    ok('module.json buildMode=release debug=false')
permissions = {entry['name'] for entry in module.get('requestPermissions', [])}
requires_jit = JIT_PERMISSION in permissions
requires_jit == (engine == 'fex') or bad(f'module JIT permission does not match the {engine} worker')
ok(f'module JIT permission={int(requires_jit)} ({engine} worker)')

libs = sorted(n for n in z.namelist() if n.startswith('libs/arm64-v8a/') and n.endswith('.so'))
{n.rsplit('/', 1)[1] for n in libs} == LIBS or bad(f'libs/arm64-v8a is {libs}')
for lib in libs:
    head = z.open(lib).read(52)
    (len(head) == 52 and head[:4] == b'\x7fELF') or bad(f'{lib} is not ELF')
    e_type, e_machine = struct.unpack('<HH', head[16:20])
    (e_type == 3 and e_machine == 183) or bad(f'{lib} is not an AArch64 ET_DYN (type={e_type}, machine={e_machine})')
ok('libs/arm64-v8a four AArch64 dynamic libraries')

# The launch contract check runs after this here-doc with the shared tool.

sums = {}
with open(f'{media}/SHA256SUMS', encoding='utf-8') as fh:
    for line in fh:
        digest, name = line.split()
        sums[name] = digest
set(sums) == {DISK} or bad(f'media SHA256SUMS is {sorted(sums)}, expected only {DISK}')
entry = f'resources/rawfile/{DISK}'
entry in z.namelist() or bad(f'HAP lacks rawfile {DISK}')
h = hashlib.sha256()
with z.open(entry) as f:
    for chunk in iter(lambda: f.read(1 << 20), b''):
        h.update(chunk)
h.hexdigest() == sums[DISK] or bad(f'rawfile {DISK} hash {h.hexdigest()[:16]} != media SHA256SUMS')
ok(f'rawfile {DISK} matches media SHA256SUMS ({h.hexdigest()[:16]})')
INITRAMFS_ENTRY not in z.namelist() or bad('HAP still carries winetong-initramfs.cpio.gz')
ok('HAP carries no initramfs rawfile; the kernel boots the disk root directly')

manifest_bytes = z.read(MANIFEST)
with open(stage_manifest_path, 'rb') as fh:
    manifest_bytes == fh.read() or bad('rawfile winetong-build.json differs from the stage record')
manifest = json.loads(manifest_bytes)
list(manifest) == FIELDS or bad(f'manifest fields are {list(manifest)}, expected {FIELDS}')
ok('rawfile winetong-build.json matches the stage record with exactly the four fields')
manifest['engine'] == engine or bad(
    f'manifest engine {manifest["engine"]!r} != stage x86-engine.txt {engine!r}')
ok(f'manifest engine={manifest["engine"]} (stage x86-engine.txt)')
len(manifest['ubuntu_series']) > 0 and all(
    c.isdigit() or c == '.' for c in manifest['ubuntu_series']) or bad(
    f'manifest ubuntu_series is {manifest["ubuntu_series"]!r}')
ok(f'manifest ubuntu_series={manifest["ubuntu_series"]} (media packages.tsv)')
manifest['media_sha256_16'] == sums.get(DISK)[:16] or bad(
    f'manifest media_sha256_16 {manifest["media_sha256_16"]!r} != media SHA256SUMS prefix')
ok(f'manifest media_sha256_16={manifest["media_sha256_16"]} (media SHA256SUMS)')
manifest['worker'] == worker_tag or bad(
    f'manifest worker {manifest["worker"]!r} != input path tag {worker_tag!r}')
ok(f'manifest worker={manifest["worker"]} (worker input path)')

# Payload assertions read the staged media rootfs, the exact tree packed into
# the disk rawfile whose hash was verified above. stage-product-media.sh
# already checked the control-service ABI and task helper while installing
# them, so this boundary only re-checks the product options that select what
# the HAP carries: renderer, DXVK and diagnostic probes.
rootfs = f'{media}/rootfs'

def rootfs_file(path):
    with open(f'{rootfs}/{path}', 'rb') as fh:
        return fh.read()

def rootfs_has(path):
    return os.path.isfile(f'{rootfs}/{path}')

renderer_entry = 'resources/rawfile/winetong-d3d-renderers.txt'
if d3d_renderers == '0':
    renderer_entry not in z.namelist() or bad('unexpected renderer options')
else:
    z.read(renderer_entry).decode().strip() == d3d_renderers or bad('renderer options disagree with stage')
    b'renderer=gl' in rootfs_file('etc/winetong/weston.ini').splitlines() or bad('renderer build lacks Weston GL')
    if d3d_renderers == '2':
        (rootfs_has('usr/local/libexec/winetong-venus.json') and
         rootfs_has('usr/local/libexec/libvulkan_virtio.so')) or bad(
            'Vulkan renderer build lacks the Venus ICD')
    ok(f'media rootfs carries the graphics configuration for {d3d_renderers} alternate renderer(s)')

dxvk_entry = 'resources/rawfile/winetong-dxvk-release.txt'
dxvk_dir = f'{rootfs}/usr/local/libexec/winetong-dxvk'
dxvk_dlls = {}
if os.path.isdir(dxvk_dir):
    for arch in ('x32', 'x64'):
        directory = f'{dxvk_dir}/{arch}'
        if os.path.isdir(directory):
            for dll in os.listdir(directory):
                path = f'{directory}/{dll}'
                if not (dll.endswith('.dll') and os.path.isfile(path)):
                    continue
                with open(path, 'rb') as fh:
                    dxvk_dlls[f'{arch}/{dll}'] = fh.read()
if dxvk_entry in z.namelist():
    z.read(dxvk_entry) == b'2.6.2\n' or bad('unrecognized DXVK release')
    (rootfs_has('usr/local/libexec/winetong-dxvk/enabled') and
     rootfs_file('usr/local/libexec/winetong-dxvk/enabled') == b'1\n') or bad(
        'DXVK profile payload is disabled')
    expected = {}
    with open(dxvk_manifest) as manifest:
        for line in manifest:
            digest, name = line.split()
            expected[name] = digest
    {name: hashlib.sha256(data).hexdigest() for name, data in dxvk_dlls.items()} == expected or bad('DXVK DLL hash mismatch')
    all(rootfs_has(name) for name in ['usr/local/libexec/winetong-dxvk/LICENSE',
        'usr/local/libexec/winetong-dxvk-prefix',
        'usr/local/libexec/winetong-venus.json',
        'usr/local/libexec/libvulkan_virtio.so']) or bad('DXVK profile payload incomplete')
    b'UML_VENUS_GRAPHICS_COMPAT\0' in rootfs_file('usr/local/libexec/libvulkan_virtio.so') or bad(
        'DXVK profile lacks the compatible Venus ICD')
    ok('media rootfs carries unmodified DXVK 2.6.2 for x86 and x64')
else:
    require_dxvk or bad('product build requires the DXVK profile; set WINETONG_REQUIRE_DXVK=0 to opt out')
    not dxvk_dlls or bad('DXVK DLLs present without the renderer option')
    enabled = f'{dxvk_dir}/enabled'
    if os.path.exists(enabled):
        with open(enabled, 'rb') as fh:
            fh.read() == b'0\n' or bad('DXVK profile is enabled without the renderer option')

probe_dir = f'{rootfs}/usr/local/libexec/winetong-probe'
enabled_path = f'{probe_dir}/enabled'
os.path.isfile(enabled_path) or bad('media rootfs lacks the winetong-probe enabled marker')
with open(enabled_path, 'rb') as fh:
    content = fh.read().strip()
if expect_desktop_probe:
    content == b'1' or bad(f'desktop probe enabled={content!r}, expected b"1"')
    for name, machine in (('desktop-probe-x86_64.exe', 0x8664), ('desktop-probe-i686.exe', 0x14c)):
        path = f'{probe_dir}/{name}'
        os.path.isfile(path) or bad(f'{name} is missing from the media rootfs')
        with open(path, 'rb') as fh:
            image = fh.read()
        image[:2] == b'MZ' or bad(f'{name} has no DOS header')
        pe_at = struct.unpack_from('<I', image, 60)[0]
        image[pe_at:pe_at + 4] == b'PE\0\0' or bad(f'{name} has no PE header')
        got = struct.unpack_from('<H', image, pe_at + 4)[0]
        got == machine or bad(f'{name} machine {got:#x}, expected {machine:#x}')
    ok('media rootfs carries the PE32+ x86-64 and PE32 i386 desktop probes')
else:
    extras = sorted(name for name in os.listdir(probe_dir) if name != 'enabled') \
        if os.path.isdir(probe_dir) else []
    not extras or bad(f'unexpected winetong-probe entries: {extras}')
    content == (b'1' if expect_probe else b'0') or bad(f'probe enabled={content!r}, expected {expect_probe}')
    ok(f'media rootfs probe flag enabled={content.decode()} (expected {"probe" if expect_probe else "no probe marker"})')

f = open(hap, 'rb')
mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
eocd = mm.rfind(b'PK\x05\x06')
eocd >= 0 or bad('HAP has no zip EOCD')
cd_size, cd_off = struct.unpack('<II', mm[eocd + 12:eocd + 20])
off, last_end = cd_off, 0
while off < eocd:
    mm[off:off + 4] == b'PK\x01\x02' or bad('corrupt HAP central directory')
    nlen, elen, clen = struct.unpack('<HHH', mm[off + 28:off + 34])
    lho = struct.unpack('<I', mm[off + 42:off + 46])[0]
    csize = struct.unpack('<I', mm[off + 20:off + 24])[0]
    lnlen, lelen = struct.unpack('<HH', mm[lho + 26:lho + 30])
    last_end = max(last_end, lho + 30 + lnlen + lelen + csize)
    off += 46 + nlen + elen + clen
signing_block = bytes(mm[last_end:cd_off])
if expect_release:
    b'"type":"release"' in signing_block or bad('signing block has no release profile')
    b'"type":"debug"' not in signing_block or bad('signing block contains a debug profile')
    re.search(rb'"bundle-name"\s*:\s*"app\.hackeris\.winetong"', signing_block) or bad(
        'release profile does not name app.hackeris.winetong')
    ok('signing block carries the release profile for app.hackeris.winetong (debug absent)')
else:
    b'"type":"debug"' in signing_block or bad('signing block has no debug profile')
    b'"type":"release"' not in signing_block or bad('signing block contains a release profile')
    ok('signing block carries a debug profile (release absent)')
if requires_jit:
    JIT_PERMISSION.encode() in signing_block or bad('FEX signing block lacks JIT permission')
    ok('FEX signing block carries JIT permission')
PY

python3 -B "$root/tools/check-launch-pair.py" --zip "$hap" \
    --member libs/arm64-v8a/libwinetong_session.so \
    --member libs/arm64-v8a/libuml_shell_worker.so

if [[ $build_app == 1 ]]; then
    mkdir -p "$product_app_dir"
    canonical="$product_app_dir/winetong-release-signed.app"
    # Same atomic replacement rule as the HAP slot below.
    tmp_app="$product_app_dir/.winetong-release-signed.app.$$"
    cp -- "$app" "$tmp_app"
    mv -f -- "$tmp_app" "$canonical"
    say "canonical APP overwritten: ${canonical#"$root"/}"
    canonical_sha=$(sha256sum -- "$canonical")
    say "canonical APP sha256 ${canonical_sha%% *}"
else
    mkdir -p "$product_hap_dir"
    canonical="$product_hap_dir/entry-default-signed.hap"
    # Copy then rename inside the same directory: the canonical path is replaced
    # atomically, so a crash mid-copy leaves the previous HAP intact. The temp
    # name carries the PID like the stage: two concurrent builds then never
    # rename from the same file (the canonical path itself stays the single
    # documented slot — the last successful build wins it).
    tmp_hap="$product_hap_dir/.entry-default-signed.hap.$$"
    cp -- "$hap" "$tmp_hap"
    mv -f -- "$tmp_hap" "$canonical"
    say "canonical HAP overwritten: ${canonical#"$root"/}"
    canonical_sha=$(sha256sum -- "$canonical")
    say "canonical HAP sha256 ${canonical_sha%% *}"
fi

rm -rf -- "$stage"
if [[ $build_app == 1 ]]; then
    say "stage directory deleted (intermediates born-deletable; durable artifact is the APP above)"
else
    say "stage directory deleted (intermediates born-deletable; durable artifact is the HAP above)"
fi
say "product build done"
