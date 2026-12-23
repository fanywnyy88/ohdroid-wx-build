#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT FEX_CHECKOUT OHOS_NDK NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

port=$(cd -- "$(dirname -- "$0")" && pwd -P)
reference=$(realpath -- "$1")
fex=$(realpath -- "$2")
ndk=$(realpath -- "$3")
output=$(realpath -m -- "$4")
test "$(git -C "$reference" rev-parse HEAD)" = "$(<"$port/../../kernel/mainline-6.18/kernarium.rev")"
test -z "$(git -C "$reference" status --porcelain)"
commit=$(awk -F '\t' '$1 == "fex" { print $5 }' "$reference/dependencies/manifest.tsv")
git -C "$fex" cat-file -e "$commit^{commit}"

mkdir -- "$output"
source="$output/source"
mkdir -- "$source"
git -C "$fex" archive "$commit" External/SoftFloat-3e External/cephes | tar -x -C "$source"
patches="$reference/dependencies/patches/fex"
while IFS=$'\t' read -r kind name; do
    [[ $kind == patch ]] || continue
    if grep -Eq '^diff --git a/External/(SoftFloat-3e|cephes)/' "$patches/$name"; then
        GIT_CEILING_DIRECTORIES="$output" git -C "$source" apply --no-index --whitespace=nowarn \
            --include='External/SoftFloat-3e/**' --include='External/cephes/**' "$patches/$name"
    fi
done < "$patches/series.tsv"

cmake -S "$reference/dependencies/softfloat" -B "$output/build" \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DCMAKE_INSTALL_PREFIX="$output/prefix" -DUML_FEX_SOURCE_DIR="$source"
cmake --build "$output/build" --parallel "${UML_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}"
cmake --install "$output/build"
printf '%s\n' "$commit" > "$output/prefix/.fex-revision"
(cd "$output/prefix" && sha256sum lib/libsoftfloat_3e.a lib/libcephes_128bit.a) > "$output/prefix/SHA256SUMS"
