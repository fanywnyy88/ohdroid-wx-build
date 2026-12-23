#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
if (( $# != 2 )); then
    printf 'usage: %s OHOS_NDK BUILD_DIR\n' "$0" >&2
    exit 2
fi
bin_dir=$(realpath -- "$1")/llvm/bin
dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
mkdir -p -- "$2"
for mode in arm thumb; do
    arch=()
    if [[ $mode == thumb ]]; then arch=(-DULIX_THUMB); fi
    "$bin_dir/clang" --target=arm-linux-gnueabihf -nostdlib -static -fuse-ld=lld \
        -Wl,-e,_start,-z,max-page-size=4096 "${arch[@]}" "$dir/arm-thumb.S" -o "$2/$mode"
    "$bin_dir/llvm-readelf" -hW "$2/$mode" | grep -E 'Class:|Machine:|Entry point'
done
