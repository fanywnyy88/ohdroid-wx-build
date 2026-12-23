#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# trim-product-rootfs.sh — packaging-time reduction of a WineTong product rootfs.
#
# Usage (repo root, run as root because the staged rootfs is root-owned):
#   WINETONG_WINE_STRIP=/path/to/llvm-strip \
#   WINETONG_WINE_READELF=/path/to/llvm-readelf \
#       bash winetong/guest/trim-product-rootfs.sh ROOTFS
#
# ROOTFS is the product rootfs copied by stage-product-media.sh, after the
# product payload (init, session, control service, DXVK, Venus ICD) has been
# installed and before pack-rootfs.sh packs it. The transformations do not
# touch Wine source or code:
#
# 1. Remove static import libraries (*.a) under /opt/wine-stable. They are
#    only inputs to winegcc; the guest does not compile Windows programs.
# 2. Strip DWARF debug sections from the PE builtins under
#    /opt/wine-stable/lib/wine/{x86_64,i386}-windows. WineHQ ships them with
#    debug info: measured 1.38 GiB before, 555 MiB after on the product media.
#    PE exports, section tables and relocations are untouched; Wine does not
#    read PE debug sections at runtime.
# 3. Delete the files of Ubuntu packages the runtime never reaches. The set
#    is computed from the dpkg database at build time, from these roots:
#      - apt, gpgv, ubuntu-keyring: package manager remnants. The guest runs
#        no package manager (dpkg itself stays: wine-stable pre-depends on it).
#      - iso-codes: optional language and country names for media tags.
#      - FreeRDP, WinPR, neatvnc and dependencies used only by the optional
#        Weston RDP, VNC and remoting backends. Libraries shared with the
#        Wine media plugins remain in the image.
#    Wine's optional components (sane, gphoto2, ALSA plugins) and everything
#    they depend on are kept; libavcodec is a hard dependency of the ALSA
#    plugins. GStreamer libav also requires the format and filter libraries.
#
# The dpkg database is left untouched. The product rootfs is a runtime image,
# never an incremental media baseline, and no package manager runs in it.
#
# Assertions (any failure exits non-zero):
#   - every removed package exists in the database and its files are gone;
#   - no *.a remains under /opt/wine-stable;
#   - every PE builtin under *-windows still parses as PE32 and carries no
#     .debug_* section;
#   - the DT_NEEDED closure of the product entry points resolves inside the
#     resulting rootfs: weston, Xwayland, seatd, systemd-udevd, udevadm, wine
#     and every Wine x86_64-unix module, the GStreamer scanner and playback
#     plugins, the Weston DRM/GL/XWayland backends, the Mesa DRI driver and,
#     when present, the Venus ICD.
#
# Environment:
#   WINETONG_WINE_STRIP    PE-capable strip. The OHOS NDK llvm-strip works;
#                          GNU binutils strip is not guaranteed to handle PE.
#   WINETONG_WINE_READELF  readelf used for the ELF closure. Defaults to
#                          llvm-readelf, then readelf.
#   WINETONG_WINE_READOBJ  llvm-readobj used for PE section assertions.
#                          Defaults to the llvm-readobj next to the strip tool,
#                          then PATH.
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s ROOTFS\n' "$0" >&2
    exit 2
fi

rootfs=$(realpath -e -- "$1") || {
    printf 'rootfs not found: %s\n' "$1" >&2
    exit 1
}
[[ -d $rootfs/opt/wine-stable ]] || {
    printf 'rootfs has no /opt/wine-stable: %s\n' "$rootfs" >&2
    exit 1
}
strip=${WINETONG_WINE_STRIP:-}
[[ -n $strip ]] || {
    printf 'WINETONG_WINE_STRIP is required (OHOS NDK llvm-strip)\n' >&2
    exit 2
}
command -v "$strip" >/dev/null || {
    printf 'strip tool not found: %s\n' "$strip" >&2
    exit 2
}
readelf=${WINETONG_WINE_READELF:-}
if [[ -z $readelf ]]; then
    readelf=$(command -v llvm-readelf || command -v readelf || true)
fi
[[ -n $readelf ]] || {
    printf 'no readelf found; set WINETONG_WINE_READELF (OHOS NDK llvm-readelf)\n' >&2
    exit 2
}
# llvm-readobj resolves PE long section names; a literal ".debug_info" string
# can legitimately remain in a stripped DLL's data (dbghelp.dll does), so the
# assertion reads the section table, not the file bytes.
readobj=${WINETONG_WINE_READOBJ:-}
if [[ -z $readobj ]]; then
    readobj=$(dirname -- "$(command -v "$strip")")/llvm-readobj
    [[ -x $readobj ]] || readobj=$(command -v llvm-readobj || true)
fi
[[ -n $readobj ]] || {
    printf 'no llvm-readobj found; set WINETONG_WINE_READOBJ (OHOS NDK llvm-readobj)\n' >&2
    exit 2
}

say() {
    printf '[trim-product-rootfs] %s\n' "$*"
}

die() {
    printf '[trim-product-rootfs] ERROR: %s\n' "$*" >&2
    exit 1
}

before_bytes=$(du -sb -- "$rootfs" | cut -f1)
say "rootfs before: $((before_bytes / 1048576)) MiB"

# ---------------------------------------------------------------------------
# 1. Ubuntu package files the runtime never reaches.
# ---------------------------------------------------------------------------
list_file=$(mktemp)
packages_file=$(mktemp)
trap 'rm -f -- "$list_file" "$packages_file"' EXIT

python3 -I - "$rootfs" "$list_file" "$packages_file" <<'PY'
import os
import re
import stat
import sys

root, list_path, packages_path = sys.argv[1:4]
status = os.path.join(root, 'var/lib/dpkg/status')

# Runtime roots: the programs init and wine-session execute, the desktop and
# session services, and the base commands they invoke. Everything reachable
# from here stays.
RUNTIME_ROOTS = [
    'winehq-stable', 'weston', 'xwayland', 'seatd', 'udev', 'systemd',
    'xkb-data', 'x11-utils', 'fonts-dejavu-core', 'fonts-wqy-zenhei',
    'libxcb-imdkit1', 'libxcursor1', 'libxi6',
    'libxrandr2', 'libxrender1', 'bash', 'coreutils', 'util-linux', 'passwd',
    'sed', 'grep', 'findutils', 'tar', 'gzip', 'mawk', 'libc-bin',
    'base-files', 'base-passwd', 'hostname', 'procps', 'libgl1', 'libegl1',
    'libgles2', 'libgbm1', 'libdrm2', 'libvulkan1', 'libinput10', 'libseat1',
    'libpixman-1-0', 'libxkbcommon0',
]
# Libraries that are reached through DT_NEEDED but not declared as package
# dependencies. Evidence: libsystemd-shared links seccomp/lzma/lz4/zstd;
# Wine's secur32/crypt32/bcrypt link gnutls; Wayland/GLib link libffi.
PINNED_LIBS = [
    'libgnutls30t64', 'libp11-kit0', 'libunistring5', 'libidn2-0',
    'libtasn1-6', 'libnettle8t64', 'libhogweed6t64', 'libgmp10', 'libffi8',
    'libseccomp2', 'liblzma5', 'liblz4-1', 'libzstd1', 'libkmod2', 'libcap2',
    'libgcrypt20', 'libgpg-error0', 'libssl3t64', 'libcrypto3',
    'libsqlite3-0', 'libnss3', 'libnspr4', 'libsoftokn3', 'libfreebl3',
    'libmount1', 'libblkid1', 'libselinux1', 'libpam0g', 'libpam-modules',
    'libaudit1', 'libapparmor1',
]
# Wine loads these components at runtime. Preserve their dependency closure
# even when an overlapping dependency is also used by a removed backend.
WINE_RUNTIME_COMPONENTS = [
    'libsane1', 'libsane-common', 'libgphoto2-6t64', 'libgphoto2-port12t64',
    'libasound2-plugins', 'gstreamer1.0-plugins-base',
    'gstreamer1.0-plugins-good', 'gstreamer1.0-libav',
]
# Removal roots. The closure below adds their exclusive dependencies; any
# package also reached from the keep roots above is retained.
REMOVE_ROOTS = [
    'apt', 'gpgv', 'ubuntu-keyring', 'iso-codes',
    'libfreerdp3-3', 'libfreerdp-server3-3', 'libwinpr3-3', 'libneatvnc0',
    'libavfilter11', 'libavformat62', 'libswscale9', 'libflite1',
    'libplacebo360',
]

stanzas = []
current = {}
with open(status, encoding='utf-8', errors='replace') as fh:
    for line in fh:
        line = line.rstrip('\n')
        if not line:
            if current:
                stanzas.append(dict(current))
                current.clear()
            continue
        if line[0] in ' \t':
            continue
        key, _, value = line.partition(': ')
        current[key] = value
if current:
    stanzas.append(dict(current))
installed = {
    s['Package']: s for s in stanzas if s.get('Status', '').endswith('installed')
}


def deps_of(name):
    out = set()
    pkg = installed[name]
    for field in ('Depends', 'Pre-Depends'):
        for group in pkg.get(field, '').split(','):
            for alternative in group.split('|'):
                match = re.match(r'\s*([A-Za-z0-9.+-]+)', alternative)
                if match and match.group(1) in installed:
                    out.add(match.group(1))
    return out


def closure(roots, blocked=frozenset()):
    seen = set()
    stack = [r for r in roots if r in installed and r not in blocked]
    while stack:
        pkg = stack.pop()
        if pkg in seen:
            continue
        seen.add(pkg)
        stack.extend(deps_of(pkg) - seen - blocked)
    return seen


wine_keep = closure(WINE_RUNTIME_COMPONENTS)
remove_roots = [p for p in REMOVE_ROOTS if p in installed and p not in wine_keep]
for pkg in REMOVE_ROOTS:
    if pkg not in installed:
        print(f'note: removal root not installed: {pkg}', file=sys.stderr)
candidate = closure(remove_roots)
reachable = closure(
    RUNTIME_ROOTS + PINNED_LIBS + list(wine_keep),
    blocked=frozenset(remove_roots),
)
removed = {
    p for p in (candidate - reachable) | set(remove_roots)
    if p in installed and p not in reachable
}

owners = {}
for pkg in installed:
    arch = installed[pkg].get('Architecture', '')
    names = []
    if arch:
        names.append(f'{pkg}:{arch}.list')
    names.append(f'{pkg}.list')
    list_path_pkg = next(
        (os.path.join(root, 'var/lib/dpkg/info', n) for n in names
         if os.path.exists(os.path.join(root, 'var/lib/dpkg/info', n))),
        None,
    )
    if list_path_pkg is None:
        continue
    with open(list_path_pkg, encoding='utf-8', errors='replace') as fh:
        for line in fh:
            path = line.rstrip('\n')
            if path and path != '/.':
                owners.setdefault(path, []).append(pkg)

files = []
raw = 0
for path, pkgs in owners.items():
    if not any(p in removed for p in pkgs):
        continue
    if any(p not in removed for p in pkgs):
        # A kept package also owns this path; it must stay.
        continue
    if not path.startswith('/') or '..' in path.split('/'):
        continue
    full = os.path.join(root, path.lstrip('/'))
    if not os.path.lexists(full):
        continue
    mode = os.lstat(full).st_mode
    if stat.S_ISREG(mode) or stat.S_ISLNK(mode):
        files.append(path)
        raw += os.lstat(full).st_size

with open(list_path, 'wb') as fh:
    for path in files:
        fh.write(path.encode() + b'\x00')
with open(packages_path, 'w', encoding='utf-8') as fh:
    fh.write('\n'.join(sorted(removed)) + '\n')

print(
    f'packages: {len(removed)} selected, {len(files)} files, '
    f'{raw} bytes ({raw / 1048576:.1f} MiB)',
    file=sys.stderr,
)
PY

if [[ -s $packages_file ]]; then
    say "removing files of: $(tr '\n' ' ' < "$packages_file")"
fi
removed_files=0
while IFS= read -r -d '' path; do
    full="$rootfs/${path#/}"
    rm -f -- "$full"
    [[ ! -e $full && ! -L $full ]] || die "failed to remove ${path}"
    removed_files=$((removed_files + 1))
done < "$list_file"
say "removed $removed_files package files"

# ---------------------------------------------------------------------------
# 2. Static import libraries.
# ---------------------------------------------------------------------------
importlib_count=$(find "$rootfs/opt/wine-stable" -type f -name '*.a' | wc -l)
if (( importlib_count > 0 )); then
    importlib_bytes=$(find "$rootfs/opt/wine-stable" -type f -name '*.a' -printf '%s\n' |
        awk '{ total += $1 } END { print total + 0 }')
    find "$rootfs/opt/wine-stable" -type f -name '*.a' -delete
    say "removed $importlib_count import libraries (${importlib_bytes} bytes)"
fi
[[ -z $(find "$rootfs/opt/wine-stable" -type f -name '*.a' -print -quit) ]] ||
    die "import libraries remain under /opt/wine-stable"

# ---------------------------------------------------------------------------
# 3. PE debug sections.
# ---------------------------------------------------------------------------
pe_count=0
pe_before=0
pe_saved=0
while IFS= read -r -d '' file; do
    kind=$(file -b -- "$file" 2>/dev/null || true)
    case $kind in
        PE32*) ;;
        *) continue ;;
    esac
    size_before=$(stat -c %s -- "$file")
    "$strip" --strip-debug -- "$file" ||
        die "strip failed (a PE-capable WINETONG_WINE_STRIP is required): ${file#"$rootfs"}"
    size_after=$(stat -c %s -- "$file")
    kind_after=$(file -b -- "$file" 2>/dev/null || true)
    case $kind_after in
        PE32*) ;;
        *) die "strip corrupted the PE header: ${file#"$rootfs"}" ;;
    esac
    sections=$("$readobj" --sections "$file") ||
        die "llvm-readobj failed: ${file#"$rootfs"}"
    if grep -qE 'Name: \.debug_' <<<"$sections"; then
        die "debug section survived strip: ${file#"$rootfs"}"
    fi
    pe_count=$((pe_count + 1))
    pe_before=$((pe_before + size_before))
    pe_saved=$((pe_saved + size_before - size_after))
done < <(
    find "$rootfs/opt/wine-stable/lib/wine" -type f -path '*-windows/*' \
        \( -name '*.dll' -o -name '*.exe' -o -name '*.sys' -o -name '*.drv' \
        -o -name '*.cpl' -o -name '*.ocx' -o -name '*.acm' -o -name '*.ax' \
        -o -name '*.com' -o -name '*.ds' \) -print0
)
(( pe_count > 0 )) || die "no PE builtins found under /opt/wine-stable/lib/wine"
say "stripped $pe_count PE builtins: $pe_before -> $((pe_before - pe_saved)) bytes"

# ---------------------------------------------------------------------------
# 4. The retained ELF tree must resolve every DT_NEEDED inside the rootfs.
# ---------------------------------------------------------------------------
python3 -I - "$rootfs" "$readelf" <<'PY'
import os
import re
import subprocess
import sys

root, readelf = sys.argv[1:3]
root = os.path.realpath(root)
scan_dirs = ['usr/lib', 'opt/wine-stable', 'usr/local/libexec', 'usr/libexec',
             'usr/bin', 'usr/sbin']
required_roots = [
    'opt/wine-stable/bin/wine',
    'usr/bin/weston',
    'usr/bin/Xwayland',
    'usr/sbin/seatd',
    'usr/lib/systemd/systemd-udevd',
    'usr/bin/udevadm',
    'usr/lib/x86_64-linux-gnu/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner',
    'usr/lib/x86_64-linux-gnu/gstreamer-1.0/libgstplayback.so',
    'usr/lib/x86_64-linux-gnu/gstreamer-1.0/libgsttypefindfunctions.so',
    'usr/lib/x86_64-linux-gnu/gstreamer-1.0/libgstavi.so',
    'usr/lib/x86_64-linux-gnu/gstreamer-1.0/libgstjpeg.so',
    'usr/lib/x86_64-linux-gnu/gstreamer-1.0/libgstlibav.so',
]
optional_roots = [
    'opt/wine-stable/bin/wineserver',
    'usr/local/libexec/libvulkan_virtio.so',
    'usr/lib/x86_64-linux-gnu/libweston-14/drm-backend.so',
    'usr/lib/x86_64-linux-gnu/libweston-14/gl-renderer.so',
    'usr/lib/x86_64-linux-gnu/libweston-14/xwayland.so',
    'usr/lib/x86_64-linux-gnu/dri/virtio_gpu_dri.so',
    'usr/lib/x86_64-linux-gnu/dri/swrast_dri.so',
]

needed = {}
sonames = {}
basenames = {}
seen = set()


def dynamic(path):
    if path in needed:
        return needed[path], sonames.get(path), needed.get(path, [])
    try:
        out = subprocess.run(
            [readelf, '-d', path], capture_output=True, text=True, timeout=30
        ).stdout
    except (OSError, subprocess.TimeoutExpired):
        out = ''
    needs = re.findall(r'\(NEEDED\).*\[(.*?)\]', out)
    soname = re.search(r'\(SONAME\).*\[(.*?)\]', out)
    needed[path] = needs
    sonames[path] = soname.group(1) if soname else None
    return needs, sonames[path], needs


for rel in scan_dirs:
    base = os.path.join(root, rel)
    if not os.path.isdir(base):
        continue
    for dirpath, _, filenames in os.walk(base, followlinks=False):
        for name in filenames:
            path = os.path.join(dirpath, name)
            real = os.path.realpath(path)
            if real in seen or not os.path.isfile(real):
                continue
            seen.add(real)
            try:
                with open(real, 'rb') as fh:
                    if fh.read(4) != b'\x7fELF':
                        continue
            except OSError:
                continue
            needs, soname, _ = dynamic(real)
            if soname:
                sonames.setdefault(soname, real)
            basenames.setdefault(os.path.basename(real), real)

roots = []
for rel in required_roots:
    path = os.path.join(root, rel)
    if not os.path.isfile(path):
        print(f'missing required entry point: /{rel}', file=sys.stderr)
        sys.exit(1)
    roots.append(os.path.realpath(path))
for rel in optional_roots:
    path = os.path.join(root, rel)
    if os.path.isfile(path):
        roots.append(os.path.realpath(path))
    else:
        print(f'note: optional entry point absent: /{rel}', file=sys.stderr)
wine_unix = os.path.join(root, 'opt/wine-stable/lib/wine/x86_64-unix')
if os.path.isdir(wine_unix):
    for name in os.listdir(wine_unix):
        path = os.path.join(wine_unix, name)
        if name.endswith('.so') and os.path.isfile(path):
            roots.append(os.path.realpath(path))

resolved = set()
errors = []
stack = list(roots)
while stack:
    path = stack.pop()
    if path in resolved:
        continue
    resolved.add(path)
    needs, _, _ = dynamic(path)
    rel_dir = os.path.dirname(path)
    for name in needs:
        candidate = os.path.join(rel_dir, name)
        target = None
        if os.path.isfile(candidate):
            target = os.path.realpath(candidate)
        else:
            target = sonames.get(name) or basenames.get(name)
        if target is None:
            errors.append(f'{path}: NEEDED {name} has no provider')
            continue
        stack.append(target)

if errors:
    for line in errors:
        print(line, file=sys.stderr)
    sys.exit(1)
print(f'ELF closure: {len(resolved)} files resolved from {len(roots)} roots',
      file=sys.stderr)
PY

after_bytes=$(du -sb -- "$rootfs" | cut -f1)
say "rootfs after: $((after_bytes / 1048576)) MiB (saved $(( (before_bytes - after_bytes) / 1048576 )) MiB)"
say "trim done"
