#!/usr/bin/env bash

set -euo pipefail

fail() {
    printf '%s\n' "prepare-source: $*" >&2
    exit 1
}

if [[ $# -lt 1 || $# -gt 2 ]]; then
    fail "usage: $0 KERNARIUM_CHECKOUT [--no-fetch|--verify]"
fi

options=()
case "${2:-}" in
    "") ;;
    --no-fetch|--verify) options+=("$2") ;;
    *) fail "unsupported option: $2" ;;
esac

line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
repo_dir=$(cd -- "$line_dir/../.." && pwd -P)
reference_dir=$(cd -- "$1" && pwd -P) || fail "cannot open reference checkout: $1"
expected_revision=$(<"$line_dir/kernarium.rev")
actual_revision=$(git -C "$reference_dir" rev-parse --verify HEAD) ||
    fail "not a Git checkout: $reference_dir"

[[ "$actual_revision" == "$expected_revision" ]] ||
    fail "Kernarium checkout is $actual_revision, expected $expected_revision"

# Keep each managed Linux checkout and its Git cache tied to the same pin.
# Older checkouts can still be used to reproduce their original overlays.
build_dir="$repo_dir/.build/kernel/mainline-6.18/$expected_revision"
mkdir -p -- "$build_dir"
exec {lock_fd}>"$build_dir/prepare.lock"
flock "$lock_fd"

reference_snapshot=$(mktemp -d "$build_dir/kernarium-tools.XXXXXX")
trap 'rm -rf -- "$reference_snapshot"' EXIT
git -C "$reference_dir" archive "$expected_revision" -- \
    kernel scripts darwin/include darwin/api dependencies/publish-prefix.py |
    tar -x -C "$reference_snapshot"
GIT_CEILING_DIRECTORIES="$build_dir" \
    git -C "$reference_snapshot" apply --no-index "$line_dir/kernarium-linux-publisher.patch"

source_config="$build_dir/source-location.conf"
printf 'UML_KERNEL_SOURCE_DIR=%s/linux\n' "$build_dir" > "$source_config"
UML_KERNEL_SOURCE_CONFIG="$source_config" \
    UML_KERNEL_METADATA_PATH="$reference_snapshot/kernel/mainline-6.18/patches/metadata.env" \
    "$reference_snapshot/kernel/mainline-6.18/scripts/prepare-source.sh" \
    --slice arm64 --cache "$build_dir/cache" "${options[@]}"
