#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build-machine check for the control stream relay.
#
# Usage: bash runtime/session/tests/check.sh
set -euo pipefail

dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
runtime=$(realpath -- "$dir/../..")
out=$(mktemp -d "${TMPDIR:-/tmp}/session-relay-check.XXXXXX")
trap 'rm -rf -- "$out"' EXIT INT TERM

cc -O2 -Wall -Wextra -Werror -std=c11 -pthread \
    -I"$runtime/session" \
    -o "$out/check_session_relay" "$dir/check_session_relay.c" "$runtime/session/session_relay.c"
"$out/check_session_relay"
