#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds the session keep-alive PE32+ program.
#
# Usage (repo root):
#   bash winetong/guest/build-keep-alive.sh OUTPUT
#
# WINETONG_PE64_CC selects the LLVM MinGW driver; the default is
# x86_64-w64-mingw32-clang. The output is checked for the PE32+ machine and
# optional-header magic that build-rootfs.sh requires for the payload.
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s OUTPUT\n' "$0" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
out=$1
cc=${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}
"$cc" -O2 -s -mwindows -Wall -Wextra -Werror -o "$out" "$here/keep-alive.c" "$here/editor-focus.c" -lws2_32
python3 - "$out" <<'PY'
from pathlib import Path
from struct import unpack
import sys

path = Path(sys.argv[1])
with path.open("rb") as image:
    dos = image.read(64)
    if len(dos) != 64 or dos[:2] != b"MZ":
        sys.exit(f"{path}: missing DOS header")
    image.seek(unpack("<I", dos[60:64])[0])
    header = image.read(26)
    if len(header) != 26 or header[:4] != b"PE\0\0" or (
        unpack("<H", header[4:6])[0], unpack("<H", header[24:26])[0]
    ) != (0x8664, 0x20B):
        sys.exit(f"{path}: unexpected PE machine or optional header")
PY
printf 'keep-alive: %s\n' "$out"
