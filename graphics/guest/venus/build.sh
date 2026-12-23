#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s SOURCE_DIR AMD64_SYSROOT BUILD_DIR OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

source_dir=$(realpath -e -- "$1")
sysroot=$(realpath -e -- "$2")
build=$(realpath -m -- "$3")
output=$(realpath -m -- "$4")
gcc_install=$(realpath -e -- "${UML_VENUS_GCC_DIR:-$sysroot/usr/lib/gcc/x86_64-linux-gnu/15}")
cc=$(command -v "${UML_VENUS_CC:-clang}")
cxx=$(command -v "${UML_VENUS_CXX:-clang++}")
ar=$(command -v "${UML_VENUS_AR:-llvm-ar}")
strip=$(command -v "${UML_VENUS_STRIP:-llvm-strip}")
ld=$(command -v "${UML_VENUS_LD:-ld.lld}")
pkg_config=$(command -v pkg-config)
meson=${UML_VENUS_MESON:-meson}

mkdir -p -- "$build" "$output"
python3 - "$build/amd64.ini" "$sysroot" "$gcc_install" "$cc" "$cxx" "$ar" "$strip" "$ld" "$pkg_config" <<'PY'
import sys
from pathlib import Path

out, sysroot, gcc, cc, cxx, ar, strip, ld, pc = sys.argv[1:]
target = ['--target=x86_64-linux-gnu', f'--sysroot={sysroot}', f'--gcc-install-dir={gcc}']
libdir = Path(sysroot) / 'usr/lib/x86_64-linux-gnu/pkgconfig'
shared = Path(sysroot) / 'usr/share/pkgconfig'
Path(out).write_text(f'''[binaries]
c = {[cc, *target]!r}
cpp = {[cxx, *target]!r}
c_ld = {ld!r}
cpp_ld = {ld!r}
ar = {ar!r}
strip = {strip!r}
pkg-config = {pc!r}

[properties]
sys_root = {sysroot!r}
pkg_config_libdir = {[str(libdir), str(shared)]!r}
needs_exe_wrapper = true

[host_machine]
system = 'linux'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
''')
PY

if [[ ! -f $build/build.ninja ]]; then
    "$meson" setup "$build" "$source_dir" --cross-file "$build/amd64.ini" \
        --buildtype=release --optimization=2 --wrap-mode=nodownload \
        -Dplatforms=x11,wayland -Dvulkan-drivers=virtio -Dgallium-drivers=[] \
        -Dopengl=false -Degl=disabled -Dglx=disabled -Dgbm=disabled \
        -Dllvm=disabled -Dvideo-codecs=[] -Ddisplay-info=disabled -Dbuild-tests=false
fi
"$meson" compile -C "$build" vulkan_virtio virtio_icd
artifacts=$build/src/virtio/vulkan
file -b -- "$artifacts/libvulkan_virtio.so" | grep -Eq '^ELF 64-bit.*x86-64'
install -m 0644 "$artifacts/libvulkan_virtio.so" "$output/"
python3 - "$artifacts" "$source_dir/src/virtio/vulkan/bcn_shaders" "$output" <<'PY'
import json
import re
import sys
from pathlib import Path

source, shaders, output = map(Path, sys.argv[1:])
manifest, = source.glob('virtio_icd*.json')
data = json.loads(manifest.read_text())
data['ICD']['library_path'] = './libvulkan_virtio.so'
(output / 'virtio_icd.json').write_text(json.dumps(data, indent=2) + '\n')

notices = {}
for shader in sorted(shaders.iterdir()):
    if shader.suffix not in ('.comp', '.h'):
        continue
    notice = re.search(r'/\* Copyright.*?\*/', shader.read_text(), re.S)
    if not notice:
        raise SystemExit(f'Missing shader copyright notice: {shader}')
    notices[notice[0]] = None
license_text = (shaders / 'LICENSE').read_text().rstrip()
(output / 'LICENSE.bcn-shaders').write_text('\n\n'.join((license_text, *notices)) + '\n')
PY
if [[ -f "$source_dir/src/virtio/vulkan/vn_tessellation_shaders.h" ]]; then
    sed -n '1,/^[[:space:]]*\*\//p' "$source_dir/src/virtio/vulkan/vn_tessellation_shaders.h" \
        > "$output/LICENSE.tessellation-domain"
fi
