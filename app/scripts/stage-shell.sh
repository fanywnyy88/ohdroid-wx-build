#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Stage the UML Minimal Alpine terminal HAP sources.
#
# Usage:
#   bash app/scripts/stage-shell.sh NEW_STAGE VMLINUX WORKER_SO ALPINE_DISK_GZ
#
# NEW_STAGE       New directory that receives a complete HAP project
# VMLINUX         Paired arm64 kernel ELF
# WORKER_SO       Paired gadget worker with UmlAppShellRun
# ALPINE_DISK_GZ  app/scripts/build-alpine-disk.sh output uml-alpine.img.gz
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s NEW_STAGE VMLINUX WORKER_SO ALPINE_DISK_GZ\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
stage=$1
kernel=$(realpath -- "$2")
worker=$(realpath -- "$3")
disk=$(realpath -- "$4")
readelf_bin=${READELF:-readelf}

bash "$root/kernel/mainline-6.18/check-shell-pair.sh" "$kernel" "$worker" --guest=arm64
if ! "$readelf_bin" -W --dyn-syms "$worker" | grep -Fw UmlAppShellRun >/dev/null; then
    printf 'UML Minimal requires a worker with the typed diagnostic entry\n' >&2
    exit 1
fi
gzip -t "$disk"
for image in "$kernel" "$worker"; do
    headers=$("$readelf_bin" -Whld "$image")
    grep -q 'Machine:.*AArch64' <<<"$headers"
    if grep -Eq 'DT_TEXTREL|\(TEXTREL\)|^[[:space:]]+LOAD.*RWE' <<<"$headers"; then
        printf 'unsupported executable mapping or relocation in %s\n' "$image" >&2
        exit 1
    fi
done

mkdir -- "$stage"
git -C "$root" archive HEAD app runtime | tar -x -C "$stage"
entry="$stage/app/entry"
bash "$root/runtime/worker/stage-execution.sh" --worker="$worker" \
    --execution=gadget \
    --manifest="$entry/src/main/module.json5" \
    --record="$stage/alpine-execution.txt"
install -D -m 644 "$kernel" "$entry/libs/arm64-v8a/libuml_kernel_image.so"
install -D -m 644 "$worker" "$entry/libs/arm64-v8a/libuml_shell_worker.so"
install -D -m 644 "$disk" "$entry/src/main/resources/rawfile/uml-alpine.img.gz"
git -C "$root" rev-parse HEAD > "$stage/source-revision.txt"
sha256sum "$kernel" "$worker" "$disk" > "$stage/inputs.sha256"
