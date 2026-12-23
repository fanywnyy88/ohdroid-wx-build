#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Refuse a renderer prefix that predates the current virglrenderer selection.
#
# Usage:
#   bash runtime/display/virgl-deps/check-prefix.sh VIRGL_PREFIX
#
# VIRGL_PREFIX   prefix/ produced by build-virgl-deps.sh; the contract the
#                script wrote sits beside it as renderer-contract.txt
#
# build-worker.sh runs this before it links a worker against the prefix. A
# prefix built from an earlier manifest or an earlier local patch still
# links, and the difference only shows on a device: a worker linked against
# the selection from before the pinned-memory gate advertised coherent
# buffers on a Zink host, and Xorg's glamor aborted on the failed map.
#
# Prints the contract's selection and local patch digests on success.
set -euo pipefail

usage()
{
    printf 'usage: %s VIRGL_PREFIX\n' "$0" >&2
}

fail()
{
    printf '[check-prefix] %s\n' "$*" >&2
    exit 1
}

if (( $# != 1 )); then
    usage
    exit 2
fi
prefix=$(realpath -e -- "$1") || fail "renderer prefix not found: $1"
contract="$prefix/../renderer-contract.txt"
[[ -f $contract ]] || fail "no renderer-contract.txt beside $prefix; build the prefix with build-virgl-deps.sh"

here=$(cd -- "$(dirname -- "$0")" && pwd -P)
source "$here/contract.sh"

field()
{
    sed -n "s/^$1=//p" "$contract"
}

mode=$(field mode)
# build-virgl-deps.sh applies the Kernarium chain only together with --venus
# and refuses the chain alone, so the mode says whether the chain's local
# patches belong to the digest.
chain=
case $mode in
    venus) chain=applied ;;
    plain) ;;
    *) fail "unknown renderer contract mode '${mode}' in $contract" ;;
esac

selection=
stale=()
if [[ $mode == venus ]]; then
    selection=$(field selection_sha256)
    [[ -n $selection ]] || fail "renderer contract has no selection_sha256: $contract"
    [[ $selection == "$(virgl_selection_sha256)" ]] || stale+=(kernarium-virglrenderer.tsv)
fi
local_patches=$(field local_patches_sha256)
[[ -n $local_patches ]] || fail "renderer contract has no local_patches_sha256: $contract"
[[ $local_patches == "$(virgl_local_patches_sha256 "$mode" "$chain")" ]] ||
    stale+=("the local patches in runtime/display/virgl-deps")
if (( ${#stale[@]} )); then
    fail "renderer prefix predates ${stale[*]}; rebuild it with build-virgl-deps.sh: $prefix"
fi
printf 'selection=%s\nlocal_patches=%s\n' "$selection" "$local_patches"
