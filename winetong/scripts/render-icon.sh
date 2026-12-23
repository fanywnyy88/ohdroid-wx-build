#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# render-icon.sh — regenerate the WineTong launcher icon PNG.
#
# Usage (repo root, or any directory):
#   bash winetong/scripts/render-icon.sh
#
# Output (product path, overwritten):
#   winetong/AppScope/resources/base/media/winetong_icon.png   1024x1024 RGBA
#
# The drawing lives in scripts/render-icon.mjs: a fixed vector construction
# evaluated at 4x supersampling, written through a local PNG encoder. Node is
# the only tool required; no image libraries are installed on this machine.
#
# The script writes a temporary file, asserts the PNG signature and the exact
# 1024x1024 RGBA header, then moves it into place. Any failure exits non-zero
# and leaves the previous PNG untouched.

set -eo pipefail

root=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
out="$root/AppScope/resources/base/media/winetong_icon.png"
tmp="$out.tmp.$$"
trap 'rm -f -- "$tmp"' EXIT

command -v node >/dev/null || {
    printf '[render-icon] ERROR: node not on PATH\n' >&2
    exit 1
}

printf '[render-icon] drawing 1024x1024 icon\n'
node "$root/scripts/render-icon.mjs" "$tmp" 1024

printf '[render-icon] asserting PNG signature and dimensions\n'
node - "$tmp" <<'NODE'
const { readFileSync } = require('node:fs');
const b = readFileSync(process.argv[2]);
const sig = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];
for (let i = 0; i < sig.length; i++) {
  if (b[i] !== sig[i]) {
    console.error('[render-icon] ERROR: bad PNG signature');
    process.exit(1);
  }
}
const w = b.readUInt32BE(16);
const h = b.readUInt32BE(20);
const depth = b[24];
const colorType = b[25];
if (w !== 1024 || h !== 1024 || depth !== 8 || colorType !== 6) {
  console.error(`[render-icon] ERROR: unexpected PNG ${w}x${h} depth=${depth} colorType=${colorType}`);
  process.exit(1);
}
console.log(`[render-icon] PNG ok ${w}x${h} RGBA`);
NODE

mv -- "$tmp" "$out"
printf '[render-icon] wrote %s\n' "$out"
