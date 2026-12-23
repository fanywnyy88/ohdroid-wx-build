#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Push the graphics-stack probe to the device's Z: share, wait for a run,
# pull the JSONL result back and print the report.
#
# Usage:
#   HDC=/path/to/hdc bash winetong/tests/run-gpu-stack-probe.sh \
#     TARGET REMOTE_Z_DIR [LOCAL_RESULT_DIR]
#
# TARGET is an hdc target (address:port); REMOTE_Z_DIR is the device path
# that the guest sees as Z: (the directory itself, not a subdirectory). The
# script never stores either value in the repository.
#
# The probe cannot be started from the host shell: open the Wine desktop's
# Z: drive and double-click gpu-stack-probe-x86_64.exe (or the i686 build),
# then leave the window alone until the probe exits. The script waits up to
# WAIT_SECONDS for a new gpu-stack-*.jsonl file and pulls every new one.
set -euo pipefail

if (( $# < 2 || $# > 3 )); then
    printf 'usage: %s TARGET REMOTE_Z_DIR [LOCAL_RESULT_DIR]\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
repo=$(cd -- "$tests/../.." && pwd -P)
target=$1
remote=${2%/}
local=${3:-"$repo/.build/winetong/gpu-stack-results"}
hdc=${HDC:-hdc}
build_dir="$repo/.build/winetong/gpu-stack-probe"
wait_seconds=${WAIT_SECONDS:-300}

if ! command -v "$hdc" >/dev/null 2>&1; then
    printf '[gpu-stack] hdc not found: %s (set HDC=...)\n' "$hdc" >&2
    exit 1
fi
mkdir -p -- "$local"

printf '[gpu-stack] build\n'
bash "$tests/build-gpu-stack-probe.sh" "$build_dir"

printf '[gpu-stack] push to %s on %s\n' "$remote" "$target"
for exe in gpu-stack-probe-x86_64.exe gpu-stack-probe-i686.exe; do
    output=$("$hdc" -t "$target" file send "$build_dir/$exe" "$remote/$exe" 2>&1)
    printf '%s\n' "$output" | grep -q 'FileTransfer finish' || {
        printf '[gpu-stack] push failed for %s:\n%s\n' "$exe" "$output" >&2
        exit 1
    }
done

before=$("$hdc" -t "$target" shell "ls '$remote'/gpu-stack-*.jsonl 2>/dev/null || true" | tr -d '\r')
printf '[gpu-stack] waiting up to %s s for a new result in %s\n' "$wait_seconds" "$remote"
printf '[gpu-stack] launch Z:\\gpu-stack-probe-x86_64.exe --tag dxvk --quick in the Wine desktop\n'

found=0
deadline=$((SECONDS + wait_seconds))
while (( SECONDS < deadline )); do
    current=$("$hdc" -t "$target" shell "ls '$remote'/gpu-stack-*.jsonl 2>/dev/null || true" | tr -d '\r')
    for path in $current; do
        name=${path##*/}
        if ! grep -Fxq -- "$path" <<< "$before"; then
            printf '[gpu-stack] pull %s\n' "$name"
            "$hdc" -t "$target" file recv "$path" "$local/$name"
            found=1
        fi
    done
    if (( found )); then
        break
    fi
    sleep 2
done

if (( ! found )); then
    printf '[gpu-stack] no new result after %s s\n' "$wait_seconds" >&2
    exit 1
fi

python3 "$tests/gpu-stack-report.py" "$local"/gpu-stack-*.jsonl
