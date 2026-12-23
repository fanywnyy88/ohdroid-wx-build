#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
if (( $# != 1 )); then
    printf 'usage: %s OUTPUT\n' "$0" >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
pkg_config=${PKG_CONFIG:-pkg-config}
compiler=${CC:-cc}
# The caller selects the guest compiler and PKG_CONFIG_SYSROOT_DIR when cross compiling.
cflags=$("$pkg_config" --cflags xcb-imdkit xcb)
ldflags=$("$pkg_config" --libs xcb-imdkit xcb)
read -r -a flags <<< "$cflags"
read -r -a libs <<< "$ldflags"
"$compiler" -std=c11 -O2 -Wall -Wextra -Werror "${flags[@]}" \
    -I"$here/../../../runtime/frontend" "$here/server.c" "${libs[@]}" -o "$1"
