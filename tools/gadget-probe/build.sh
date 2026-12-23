#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: $0 <OHOS NDK native directory> <output directory>" >&2
    exit 2
fi

ndk=$1
output=$2
src=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
mkdir -p -- "$output"

image="$output/libuml_gadget_preflight.so"
"$ndk/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$ndk/sysroot" \
    -std=c11 -O2 -fPIC -fvisibility=hidden -Wall -Wextra -Werror -shared \
    -Wl,-z,defs,-z,relro,-z,now,-z,noexecstack -Wl,-T,"$src/region.ld" \
    "$src/worker.c" "$src/region.S" -lhilog_ndk.z -o "$image"
"$ndk/llvm/bin/llvm-readelf" -W -h -S -l -d -r -s "$image" > "$output/elf.txt"
