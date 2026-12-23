#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the OHOS arm64 GLib and libslirp prefix from the pinned Kernarium
# dependencies.
#
# Environment:
#   UML_NETWORK_SUBPROJECTS  Optional directory holding extracted GLib wrap
#                            subprojects, named as the directory= entries in
#                            glib/subprojects/*.wrap (pcre2-10.46,
#                            proxy-libintl-0.5 and libffi-3.5.2 for the
#                            current pin). When set,
#                            the trees are copied into the fresh checkout
#                            before Meson setup, so the build does not depend on
#                            github.com release downloads. The trees must come
#                            from an extraction of the same wrap versions.
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT OHOS_NDK NEW_BUILD_DIRECTORY\n' "$0" >&2
    exit 2
fi

port_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
repo=$(realpath -- "$1")
ndk=$(realpath -- "$2")
revision=$(cat "$port_dir/../../kernel/mainline-6.18/kernarium.rev")
mkdir -- "$3"
work=$(realpath -- "$3")
prefix="$work/prefix"
mkdir -p "$prefix/lib/pkgconfig" "$prefix/include/slirp"
git -C "$repo" show "$revision:dependencies/manifest.tsv" > "$work/dependencies.tsv"

checkout_dependency() {
    local name=$1 directory=$2 url commit
    read -r url commit < <(awk -F '\t' -v name="$name" '$1 == name {print $4, $5}' "$work/dependencies.tsv")
    git init -q "$directory"
    git -C "$directory" remote add origin "$url"
    git -C "$directory" fetch --depth=1 origin "$commit"
    git -C "$directory" checkout --detach "$commit"
}

checkout_dependency glib-ios "$work/glib"
git -C "$work/glib" submodule update --init --depth 1 subprojects/gvdb
pcre_directory=$(sed -nE 's/^directory[[:space:]]*=[[:space:]]*(.+)$/\1/p' "$work/glib/subprojects/pcre2.wrap")
intl_directory=$(sed -nE 's/^directory[[:space:]]*=[[:space:]]*(.+)$/\1/p' "$work/glib/subprojects/proxy-libintl.wrap")
libffi_directory=$(sed -nE 's/^directory[[:space:]]*=[[:space:]]*(.+)$/\1/p' "$work/glib/subprojects/libffi.wrap")
if [[ -n ${UML_NETWORK_SUBPROJECTS:-} ]]; then
    cache=$(realpath -e -- "$UML_NETWORK_SUBPROJECTS")
    for name in "$pcre_directory" "$intl_directory" "$libffi_directory"; do
        [[ -d "$cache/$name" ]] ||
            { printf 'Missing cached subproject: %s\n' "$cache/$name" >&2; exit 1; }
        cp -a -- "$cache/$name" "$work/glib/subprojects/$name"
    done
fi
checkout_dependency libslirp "$work/slirp"
git -C "$repo" archive "$revision" scripts/patch_series.py dependencies/patches/libslirp | tar -x -C "$work"
series="$work/dependencies/patches/libslirp"
expected=$(awk '$1 == "tree" {print $2}' "$series/series.tsv")
python3 -B "$work/scripts/patch_series.py" apply --repo "$work/slirp" --series-dir "$series" --expect-tree "$expected"
git -C "$work/slirp" apply "$port_dir/libslirp-ohos.patch"

cat > "$work/ohos-arm64.ini" <<EOF
[binaries]
c = ['$ndk/llvm/bin/clang', '--target=aarch64-linux-ohos', '--sysroot=$ndk/sysroot']
cpp = ['$ndk/llvm/bin/clang++', '--target=aarch64-linux-ohos', '--sysroot=$ndk/sysroot']
ar = '$ndk/llvm/bin/llvm-ar'
strip = '$ndk/llvm/bin/llvm-strip'
pkg-config = 'pkg-config'

[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'

[properties]
needs_exe_wrapper = true
pkg_config_libdir = ['$prefix/lib/pkgconfig']
EOF

cross_args=(--cross-file "$work/ohos-arm64.ini" --prefix "$prefix" --libdir=lib
    --buildtype=release -Ddefault_library=static)
jobs=${UML_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
meson setup "$work/glib-build" "$work/glib" "${cross_args[@]}" \
    -Dtests=false -Dintrospection=disabled -Dman-pages=disabled -Dlibmount=disabled -Dselinux=disabled \
    -Dsysprof=disabled -Dnls=disabled -Dlibelf=disabled -Ddtrace=disabled -Dsystemtap=disabled -Dpcre2:jit=disabled

pcre="subprojects/$pcre_directory/libpcre2-8.a"
intl="subprojects/$intl_directory/libintl.a"
ninja -C "$work/glib-build" -j "$jobs" glib/libglib-2.0.a "$pcre" "$intl"
if grep -Eq '^#define SUPPORT_JIT([[:space:]]|$)' "$work/glib-build/subprojects/$pcre_directory/config.h"; then
    printf 'PCRE2 was built with JIT enabled\n' >&2
    exit 1
fi

cat > "$prefix/lib/pkgconfig/glib-2.0.pc" <<EOF
Name: GLib
Description: OHOS arm64 GLib core
Version: $(awk -F '\t' '$1 == "glib-ios" {print $2}' "$work/dependencies.tsv")
Cflags: -I"$work/glib/glib" -I"$work/glib" -I"$work/glib-build/glib" -I"$work/glib-build"
Libs: "$work/glib-build/glib/libglib-2.0.a" "$work/glib-build/$pcre" "$work/glib-build/$intl"
EOF
meson setup "$work/slirp-build" "$work/slirp" "${cross_args[@]}" -Dstatic=true
ninja -C "$work/slirp-build" -j "$jobs" libslirp.a

(
    cd "$work/slirp-build"
    ar="$ndk/llvm/bin/llvm-ar"
    mapfile -t members < <("$ar" t libslirp.a)
    "$ar" crs "$prefix/lib/libslirp.a" "${members[@]}"
)
install -m 644 "$work/glib-build/glib/libglib-2.0.a" "$work/glib-build/$pcre" "$work/glib-build/$intl" "$prefix/lib/"
install -m 644 "$work/slirp/src/libslirp.h" "$work/slirp-build/libslirp-version.h" "$prefix/include/slirp/"
sha256sum "$prefix"/lib/*.a "$prefix"/include/slirp/*.h > "$prefix/SHA256SUMS"
printf '%s\n' "$revision" > "$prefix/kernarium.rev"
