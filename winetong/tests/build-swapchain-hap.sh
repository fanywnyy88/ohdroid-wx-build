#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Usage: build-swapchain-hap.sh VMLINUX WORKER MEDIA SIGNING_JSON OUTPUT_HAP
set -euo pipefail

if (( $# != 5 )); then
    printf 'usage: %s VMLINUX WORKER MEDIA SIGNING_JSON OUTPUT_HAP\n' "$0" >&2
    exit 2
fi
tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
root=$(cd -- "$tests/../.." && pwd -P)
kernel=$(realpath -e -- "$1")
worker=$(realpath -e -- "$2")
media=$(realpath -e -- "$3")
signing=$(realpath -e -- "$4")
output=$(realpath -m -- "$5")
[[ ! -e $output && -d $(dirname -- "$output") ]]

work=$(mktemp -d "${TMPDIR:-/tmp}/wt-swapchain-hap.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
WINETONG_STAGE_EXECUTION=gadget bash "$root/winetong/scripts/stage.sh" "$work/stage" "$kernel" "$worker" "$media"
GIT_CEILING_DIRECTORIES="$work" git -C "$work/stage" apply "$tests/swapchain-diagnostic.patch"
product="$work/stage/winetong"
(cd -- "$product" && "${OHPM:-ohpm}" install --all)
node "$root/tools/build-signed.js" "$product" "$signing"
hap="$product/entry/build/default/outputs/default/entry-default-signed.hap"
test -s "$hap"

disk_hash=$(unzip -p "$hap" resources/rawfile/winetong-ubuntu-amd64.img.gz | sha256sum)
read -r expected_hash _ < "$media/SHA256SUMS"
[[ ${disk_hash%% *} == "$expected_hash" ]]
sign_tool="${DEVECO_SDK_HOME:?}/default/openharmony/toolchains/lib/hap-sign-tool.jar"
java -jar "$sign_tool" verify-app -inFile "$hap" -outCertChain "$work/chain.cer" -outProfile "$work/profile.p7b"
cp -- "$hap" "$output"
sha256sum -- "$output"
