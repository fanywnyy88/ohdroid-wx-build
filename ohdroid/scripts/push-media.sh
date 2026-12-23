#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Push the read-only Android system disk into the installed Ohdroid app.
#
# Usage:
#   bash ohdroid/scripts/push-media.sh HDC_DEVICE SYSTEM_IMG
#
# HDC_DEVICE  hdc target, for example an address:port
# SYSTEM_IMG  WORK_ROOT/media/android-system.img from build-android.sh
#
# The app reads /data/app/el2/100/base/app.hackeris.ohdroid/haps/entry/files/
# android-system.img. Keep the app stopped while the file is replaced.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s HDC_DEVICE SYSTEM_IMG\n' "$0" >&2
    exit 2
fi

device=$1
system=$(realpath -- "$2")
[[ -s $system ]] || { printf 'Missing system image: %s\n' "$system" >&2; exit 1; }
bundle=app.hackeris.ohdroid
files_dir="/data/app/el2/100/base/$bundle/haps/entry/files"
hdc_bin=${HDC:-hdc}

"$hdc_bin" -t "$device" shell "mkdir -p '$files_dir'"
"$hdc_bin" -t "$device" file send "$system" "$files_dir/android-system.img"
"$hdc_bin" -t "$device" shell "chmod 0444 '$files_dir/android-system.img'; ls -l '$files_dir/android-system.img'"
