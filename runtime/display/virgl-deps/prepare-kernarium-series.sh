#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Extract the reviewed Kernarium virglrenderer patch selection from the pinned
# commit into a fresh directory.
#
# Usage:
#   bash runtime/display/virgl-deps/prepare-kernarium-series.sh \
#       KERNARIUM_CHECKOUT NEW_OUTPUT_DIRECTORY
#
# KERNARIUM_CHECKOUT  Git checkout that contains kernel/mainline-6.18/kernarium.rev
# NEW_OUTPUT_DIRECTORY Created by this script; receives patches/ and series.txt
#
# The script rejects a checkout without the pinned commit, a manifest and lock
# that disagree, an entry whose blob differs from the commit, and an empty or
# out-of-order selection.
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT NEW_OUTPUT_DIRECTORY\n' "$0" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../../.." && pwd -P)
checkout=$(realpath -- "$1")
out=$(realpath -m -- "$2")
manifest="$here/kernarium-virglrenderer.tsv"
lock="$root/kernel/mainline-6.18/kernarium.rev"

fail()
{
    printf '[kernarium-series] %s\n' "$*" >&2
    exit 1
}

[[ -f $manifest ]] || fail "missing manifest: $manifest"
[[ -f $lock ]] || fail "missing Kernarium revision lock: $lock"
revision=$(cat "$lock")
manifest_revision=$(sed -n 's/^revision=//p' "$manifest")
[[ $manifest_revision == "$revision" ]] ||
    fail "manifest revision $manifest_revision does not match $lock ($revision)"
git -C "$checkout" cat-file -e "$revision^{commit}" 2>/dev/null ||
    fail "Kernarium checkout does not contain $revision"

mkdir -- "$out"
mkdir -- "$out/patches"
git -C "$checkout" show "$revision:dependencies/patches/virglrenderer/series.tsv" \
    > "$out/upstream-series.tsv"
series_tree=$(awk -F'\t' '$1 == "tree" { print $2 }' "$out/upstream-series.tsv")
manifest_tree=$(sed -n 's/^upstream_series_tree=//p' "$manifest")
[[ $series_tree == "$manifest_tree" ]] ||
    fail "upstream series tree $series_tree does not match manifest $manifest_tree"

mapfile -t selected < <(awk -F'\t' '$1 == "patch" { print $2 "\t" $3 }' "$manifest")
(( ${#selected[@]} > 0 )) ||
    fail "manifest has no patches"
mapfile -t upstream < <(awk -F'\t' '$1 == "patch" { print $2 }' "$out/upstream-series.tsv")
: > "$out/series.txt"
position=0
for entry in "${selected[@]}"; do
    IFS=$'\t' read -r blob name <<< "$entry"
    [[ $blob =~ ^[0-9a-f]{40}$ && -n $name ]] ||
        fail "invalid manifest entry: $entry"
    git -C "$checkout" show "$revision:dependencies/patches/virglrenderer/$name" \
        > "$out/patches/$name" ||
        fail "missing upstream patch: $name"
    actual=$(git hash-object -- "$out/patches/$name")
    [[ $actual == "$blob" ]] ||
        fail "blob mismatch for $name: manifest $blob, commit $actual"
    found=0
    while (( position < ${#upstream[@]} )); do
        if [[ ${upstream[position]} == "$name" ]]; then
            found=1
            ((position += 1))
            break
        fi
        ((position += 1))
    done
    if (( found == 0 )); then
        fail "$name is not in upstream series order at $revision"
    fi
    printf '%s\n' "$name" >> "$out/series.txt"
done

(
    cd -- "$here"
    sha256sum kernarium-virglrenderer.tsv
) > "$out/manifest.sha256"
printf '[kernarium-series] selected=%d revision=%s tree=%s\n' \
    "${#selected[@]}" "$revision" "$series_tree"
