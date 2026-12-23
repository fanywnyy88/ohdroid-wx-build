#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT FEX_CHECKOUT NEW_WORKTREE\n' "$0" >&2
    exit 2
fi

port=$(cd -- "$(dirname -- "$0")" && pwd -P)
reference=$(realpath -- "$1")
fex=$(realpath -- "$2")
output=$(realpath -m -- "$3")
revision=$(<"$port/../../kernel/mainline-6.18/kernarium.rev")
manifest="$reference/dependencies/manifest.tsv"
test "$(git -C "$reference" rev-parse HEAD)" = "$revision"
test -z "$(git -C "$reference" status --porcelain)"

commit=$(awk -F '\t' '$1=="fex"{print $5}' "$manifest")
series_name=$(awk -F '\t' '$1=="fex"{print $7}' "$manifest")
series="$reference/dependencies/$series_name"
git -C "$fex" cat-file -e "$commit^{commit}"
test ! -e "$output"
git -C "$fex" worktree add --detach "$output" "$commit"

while IFS=$'\t' read -r kind filename; do
    [[ $kind == patch ]] || continue
    git -C "$output" apply --index --whitespace=nowarn -- "$(dirname -- "$series")/$filename"
done < "$series"
expected=$(awk -F '\t' '$1=="tree"{print $2}' "$series")
actual=$(git -C "$output" write-tree)
test "$actual" = "$expected"
printf 'FEXCore source tree %s\n' "$actual"

for name in fmt xxhash unordered-dense; do
    folder="$output/External/${name//-/_}"
    IFS=$'\t' read -r url dependency < <(awk -F '\t' -v name="$name" '$1==name{print $4 "\t" $5}' "$manifest")
    git -C "$folder" init -q
    git -C "$folder" fetch -q --depth=1 "$url" "$dependency"
    git -C "$folder" checkout -q --detach FETCH_HEAD
    test "$(git -C "$folder" rev-parse HEAD)" = "$dependency"
done
