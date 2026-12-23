#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build-machine check for the initramfs descriptor contract.
#
# Usage: bash runtime/session/tests/check_initramfs_source.sh
# Compiles check_initramfs_source.cpp against runtime/session and runs it.
# The test prints INITRAMFS_SOURCE_CHECK=pass and exits 0 on success.
set -euo pipefail

dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
runtime=$(realpath -- "$dir/../..")
out=$(mktemp -d "${TMPDIR:-/tmp}/initramfs-source-check.XXXXXX")
trap 'rm -rf -- "$out"' EXIT INT TERM

c++ -O2 -Wall -Wextra -Werror -std=c++20 \
    -I"$runtime/session" \
    -o "$out/check_initramfs_source" "$dir/check_initramfs_source.cpp"
"$out/check_initramfs_source"
