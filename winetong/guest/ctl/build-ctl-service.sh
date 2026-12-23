#!/usr/bin/env bash
# Builds the WineTong guest control service binary for the amd64 guest.
# The binary must run unmodified in the Ubuntu amd64 guest, so the output is
# always a statically linked x86-64 ELF; the check below fails otherwise.
# On an x86_64 build machine plain cc does this directly. On any other host
# point WINETONG_CTL_CC at a cross driver (compile-and-link command that
# accepts the flags below).
#
# Usage: bash winetong/guest/ctl/build-ctl-service.sh <output-dir>
# Output: <output-dir>/winetong_ctl (x86-64 ELF, statically linked)
set -euo pipefail

if [[ $# != 1 ]]; then
    printf 'usage: %s <output-dir>\n' "$0" >&2
    exit 2
fi

line_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
out_dir=$1
mkdir -p -- "$out_dir"
cc_bin=${WINETONG_CTL_CC:-cc}

echo '== compile winetong_ctl.c =='
# shellcheck disable=SC2086
"$cc_bin" -O2 -s -static -Wall -Wextra -Werror -std=c11 \
    -I"$line_dir" \
    -o "$out_dir/winetong_ctl" "$line_dir/winetong_ctl.c"

echo '== verify the ELF target =='
test -x "$out_dir/winetong_ctl"
file_out=$(file -b "$out_dir/winetong_ctl")
printf '%s\n' "$file_out"
printf '%s\n' "$file_out" | grep -q 'x86-64' || {
    printf 'not an x86-64 binary: %s\n' "$file_out" >&2
    exit 1
}
printf '%s\n' "$file_out" | grep -q 'statically linked' || {
    printf 'not statically linked: %s\n' "$file_out" >&2
    exit 1
}
printf 'OK: %s/winetong_ctl\n' "$out_dir"
