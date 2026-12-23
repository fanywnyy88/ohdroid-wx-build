#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 6 )); then
    printf 'usage: %s AMD64_SYSROOT GNU_CXX_INCLUDE AMD64_LIBDIR VULKAN_INCLUDE BCN_ARCHIVE NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
sysroot=$(realpath -e -- "$1")
cxx_include=$(realpath -e -- "$2")
libdir=$(realpath -e -- "$3")
vulkan_include=$(realpath -e -- "$4")
archive=$(realpath -e -- "$5")
out=$(realpath -m -- "$6")
cxx=${WINETONG_AMD64_CXX:-clang++}
gcc_version=${WINETONG_AMD64_GCC_VERSION:-15}
gcc_libdir=${WINETONG_AMD64_GCC_LIBDIR:-"$sysroot/usr/lib/gcc/x86_64-linux-gnu/$gcc_version"}
libc_crt="$sysroot/usr/lib/x86_64-linux-gnu"
linker=$(command -v "${WINETONG_LLD:-ld.lld}")
glslc=${WINETONG_GLSLC:-glslc}
slangc=${WINETONG_SLANGC:-slangc}
for object in "$libc_crt"/{crti,crtn}.o "$gcc_libdir"/{crtbeginS,crtendS}.o; do
    if [[ ! -r $object ]]; then
        printf 'missing amd64 shared-library startup object: %s\n' "$object" >&2
        exit 1
    fi
done

# leegao/bcn_layer commit 50993a2d51772567de9c36de4d523652773f0899, MIT.
printf '%s  %s\n' 10ae457b809c273f713d4b8aea69bd653fc58bffc35a7647aa9ef6904f6dcca8 "$archive" | sha256sum -c
mkdir -- "$out"
build=$(mktemp -d "$out/.build.XXXXXX")
trap 'rm -rf -- "$build"' EXIT
mkdir -- "$build/upstream" "$build/gen" "$build/obj"
tar xf "$archive" --strip-components=1 -C "$build/upstream"
export GIT_CEILING_DIRECTORIES="$build"
(cd "$build/upstream" && git apply --no-index \
    "$tests/d3d9-bcn-probe.patch" "$tests/bcn-promoted-queries.patch" && \
    git apply --no-index --unidiff-zero "$tests/bcn-image-limits.patch" "$tests/bcn-raw-transfer.patch")
src=$build/upstream/src
gen=$build/gen

compile_shader() {
    "$glslc" -c -I "$src" "$1" -o "$gen/$2.spv"
}

for shader in s3tc rgtc bc6 bc7 s3tc_iv rgtc_iv bc6_iv bc7_iv watermark; do
    compile_shader "$src/$shader.comp" "$shader"
done
for shader in etc2_encode astc_encoder analyze_astc_parameters; do
    "$slangc" "$src/$shader.slang" -target glsl -line-directive-mode none > "$gen/$shader.comp"
    compile_shader "$gen/$shader.comp" "$shader"
done
"$slangc" "$src/astc_encoder.slang" -target glsl -line-directive-mode none -D ENABLE_DEBUG > "$gen/astc_encoder_debug.comp"
compile_shader "$gen/astc_encoder_debug.comp" astc_encoder_debug

python3 - "$gen" "$src" <<'PY'
import sys
from pathlib import Path

out, src = map(Path, sys.argv[1:])
for path in sorted(out.glob('*.spv')) + [src / 'lut2.bin', src / 'astc_2p_lut_s2.bin']:
    data = path.read_bytes()
    name = path.name.replace('.', '_')
    header = name if path.suffix == '.spv' else path.stem
    rows = [', '.join(f'0x{byte:02x}' for byte in data[i:i + 12]) for i in range(0, len(data), 12)]
    (out / f'{header}.h').write_text(f'alignas(4) unsigned char {name}[] = {{\n    '
                                    + ',\n    '.join(rows)
                                    + f'\n}};\nunsigned int {name}_len = {len(data)};\n')
PY

target=(--target=x86_64-linux-gnu --sysroot="$sysroot")
for source in "$src/"*.cpp; do
    name=${source##*/}
    "$cxx" "${target[@]}" -std=c++17 -O2 -fPIC -c \
        -isystem "$cxx_include/c++/$gcc_version" -isystem "$cxx_include/x86_64-linux-gnu/c++/$gcc_version" \
        -isystem "$vulkan_include" -I "$src" -I "$gen" "$source" -o "$build/obj/${name%.cpp}.o"
done
"$cxx" "${target[@]}" -nostdlib --ld-path="$linker" -shared -Wl,-z,defs \
    -o "$out/libbcn_layer.so" "$libc_crt/crti.o" "$gcc_libdir/crtbeginS.o" "$build/obj/"*.o \
    -L "$libdir" -l:libstdc++.so.6 -l:libgcc_s.so.1 -l:libm.so.6 -lc \
    "$gcc_libdir/crtendS.o" "$libc_crt/crtn.o"
file -b -- "$out/libbcn_layer.so" | grep -Eq '^ELF 64-bit.*x86-64'
sed 's|@JSON_LIBRARY_PATH@|./|' "$build/upstream/libbcn_layer.json.in" > "$out/libbcn_layer.json"
cp -- "$build/upstream/LICENSE" "$out/LICENSE"
