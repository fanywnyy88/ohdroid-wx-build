#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build-machine check of the host's AGP1 gamepad frames against the upstream
# golden contract.
#
# Usage: bash runtime/gamepad/tests/check.sh KERNARIUM_CHECKOUT
#
# KERNARIUM_CHECKOUT  Pinned Kernarium git checkout; the golden frames are
#                     tests/unit/andarium/fixtures/gamepad-golden-frames.txt
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT\n' "$0" >&2
    exit 2
fi

dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
runtime=$(realpath -- "$dir/../..")
kernarium=$(realpath -e -- "$1")
golden="$kernarium/tests/unit/andarium/fixtures/gamepad-golden-frames.txt"
[[ -f $golden ]] || { printf 'Golden frames not found: %s\n' "$golden" >&2; exit 1; }

out=$(mktemp -d "${TMPDIR:-/tmp}/gamepad-check.XXXXXX")
trap 'rm -rf -- "$out"' EXIT INT TERM

compiler=("${CXX:-c++}" -std=c++17 -O2 -Wall -Wextra -Werror)
"${compiler[@]}" -I"$runtime" "$dir/check.cpp" "$runtime/gamepad/agp1.cpp" -o "$out/gamepad-check"
"$out/gamepad-check" "$golden"
