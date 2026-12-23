#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT LINUX_CHECKOUT NEW_X86_CHECKOUT\n' "$0" >&2
    exit 2
fi

line=$(cd -- "$(dirname -- "$0")" && pwd -P)
reference=$(realpath -- "$1")
linux=$(realpath -- "$2")
worktree=$(realpath -m -- "$3")
slice="$line/x86_64"

identity() { awk -F '\t' -v key="$1" '$1 == key { print $2 }' "$slice/series.tsv"; }
verify_tree() {
    local actual
    actual=$(git -C "$1" rev-parse "$2^{tree}")
    if [[ $actual != "$3" ]]; then
        printf 'unexpected source tree for %s (%s, expected %s)\n' "$2" "$actual" "$3" >&2
        exit 1
    fi
}

test "$(git -C "$reference" rev-parse HEAD)" = "$(<"$line/kernarium.rev")"
test -z "$(git -C "$reference" status --porcelain)"
test ! -e "$worktree"
verify_tree "$linux" codex/linux-6.18-darwin "$(identity arm64-reference)"
git -C "$linux" worktree add --detach "$worktree" codex/linux-6.18-darwin

upstream="$reference/kernel/mainline-6.18/slices/x86_64/patches/series"
mapfile -t patches < <(awk -F '\t' -v path="$upstream" '$1 == "patch" { print path "/" $2 }' "$upstream/series.tsv")
git -C "$worktree" am "${patches[@]}"
verify_tree "$worktree" HEAD "$(identity x86-reference)"

overlay="$line/ohos-patches"
patches=()
while IFS=$'\t' read -r kind name; do
    [[ $kind == patch ]] || continue
    if [[ -f "$slice/$name" ]]; then
        patches+=("$slice/$name")
    else
        patches+=("$overlay/$name")
    fi
done < "$overlay/series.tsv"
while IFS=$'\t' read -r kind name; do
    [[ $kind == patch ]] || continue
    patches+=("$slice/$name")
done < "$slice/series.tsv"
git -C "$worktree" am -3 "${patches[@]}"
verify_tree "$worktree" HEAD "$(identity tree)"
