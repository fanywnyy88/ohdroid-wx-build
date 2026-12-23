#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Usage: build-prime-trace-kernel.sh LINUX_CHECKOUT OHOS_NDK NEW_WORK_DIR
set -euo pipefail
if (( $# != 3 )); then
    printf 'usage: %s LINUX_CHECKOUT OHOS_NDK NEW_WORK_DIR\n' "$0" >&2
    exit 2
fi
here=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$here/../../.." && pwd -P)
linux=$(realpath -e -- "$1")
ndk=$(realpath -e -- "$2")
work=$(realpath -m -- "$3")
series=kernel/mainline-6.18/ohos-patches/series.tsv
source_tree=$(git -C "$linux" rev-parse 'HEAD^{tree}')
grep -Fxq $'tree\t'"$source_tree" "$root/$series"
mkdir -- "$work"
mkdir -- "$work/project"
git -C "$root" archive HEAD kernel runtime ulix/kernel | tar -x -C "$work/project"
git -C "$linux" worktree add --detach "$work/linux" HEAD
git -C "$work/linux" apply --index --unidiff-zero "$here/prime-resource-response.patch"
git -C "$work/linux" -c user.name='UML diagnostics' -c user.email='diagnostics@localhost' \
    commit --no-gpg-sign -m 'Record Virtio GPU resource responses for PRIME acceptance'
trace_tree=$(git -C "$work/linux" rev-parse 'HEAD^{tree}')
sed -i "s/^tree[[:space:]].*$/tree\t$trace_tree/" "$work/project/$series"
printf '\n# test-only patch sha256 %s\n' "$(sha256sum "$here/prime-resource-response.patch" | cut -d ' ' -f 1)" \
    >> "$work/project/$series"
bash "$work/project/kernel/mainline-6.18/build-disk-kernel.sh" "$work/linux" "$ndk" \
    "$work/kernel" "$work/project/ulix/kernel/desktop.tsv"
