#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the guest-side camera probe as a static AArch64 binary with the OHOS
# NDK's clang. The guest's Android kernel runs static musl binaries; the
# binary has no interpreter, so it does not need the OHOS loader.
#
# Usage:
#   bash ohdroid/scripts/build-guest-probe.sh NDK OUTPUT
#
# NDK     HarmonyOS NDK root (contains llvm/bin/clang)
# OUTPUT  Binary path to write
#
# Source: ohdroid/guest/camera-probe.c
# Push and run:
#   python3 ohdroid/scripts/padb.py HOST PORT push SOURCE /data/local/tmp/camera-probe 0755
#   python3 ohdroid/scripts/padb.py HOST PORT shell /data/local/tmp/camera-probe /dev/video10
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s NDK OUTPUT\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
ndk=$(realpath -e -- "$1")
output=$2
clang="$ndk/llvm/bin/clang"
[[ -x $clang ]] || { printf 'clang not found under %s\n' "$ndk" >&2; exit 1; }

mkdir -p -- "$(dirname -- "$output")"
"$clang" --target=aarch64-linux-ohos -static -O2 -Wall -Wextra -Werror \
    -o "$output" "$root/ohdroid/guest/camera-probe.c"
file "$output" | grep -q 'ARM aarch64' ||
    { printf 'probe is not an AArch64 binary: %s\n' "$output" >&2; exit 1; }
printf 'built %s\n' "$output"
