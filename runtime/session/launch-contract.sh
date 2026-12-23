#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Print the shared launcher/worker launch contract digest.
#
# Usage:
#   bash runtime/session/launch-contract.sh [SESSION_DIR]
#
# SESSION_DIR defaults to this script's directory. The header list is
# launch_headers.txt; both the CMake target and this script read that file, so
# the worker and launcher cannot silently disagree about the covered ABI.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
session=$(realpath -m -- "${1:-$here}")
headers="$session/launch_headers.txt"

[[ -f $headers ]] || { printf 'Missing launch header list: %s\n' "$headers" >&2; exit 1; }
while IFS= read -r header; do
    [[ -n $header ]] || continue
    [[ -f $session/$header ]] || {
        printf 'Missing launch header: %s\n' "$session/$header" >&2
        exit 1
    }
    printf '%s %s\n' "$header" "$(sha256sum -- "$session/$header" | cut -d' ' -f1)"
done < "$headers" | sha256sum | cut -d' ' -f1
