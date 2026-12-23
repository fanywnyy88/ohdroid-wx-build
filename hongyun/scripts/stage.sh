#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 4 || $# > 5 )) || [[ -n ${5:-} && $5 != --reuse-installed-system ]]; then
    printf 'usage: %s NEW_STAGE VMLINUX WORKER_SO MEDIA_DIR [--reuse-installed-system]\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
stage=$(realpath -m -- "$1")
kernel=$(realpath -- "$2")
worker=$(realpath -- "$3")
media=$(realpath -- "$4")
system="$media/hongyun-system.img"
initramfs="$media/hongyun-initramfs.cpio.gz"
seed="$media/hongyun-state-seed.img.gz"
manifest="$media/hongyun-media.json"
reuse=${5:-}

bash "$root/kernel/mainline-6.18/check-shell-pair.sh" "$kernel" "$worker" \
    --guest=arm64 --renderer=2d --input=absolute-pointer
readelf_bin=${READELF:-readelf}
for image in "$kernel" "$worker"; do
    headers=$("$readelf_bin" -Whld "$image")
    if ! grep -q 'Machine:.*AArch64' <<< "$headers" ||
        grep -Eq 'DT_TEXTREL|\(TEXTREL\)|^[[:space:]]+LOAD.*RWE' <<< "$headers"; then
        printf 'Unexpected architecture or executable mapping in %s\n' "$image" >&2
        exit 1
    fi
done
symbols=$("$readelf_bin" -W --dyn-syms "$worker")
grep -wq UmlWorkerRun <<< "$symbols"
config="$(dirname -- "$kernel")/.config"
for item in CONFIG_F2FS_FS CONFIG_ANDROID_BINDER_IPC CONFIG_ACCESS_TOKENID; do
    if ! grep -Fxq "$item=y" "$config"; then
        printf 'The OpenHarmony guest requires %s=y in %s\n' "$item" "$config" >&2
        exit 1
    fi
done

gzip -t -- "$initramfs" "$seed"
digest=$(sha256sum < "$system")
packed_manifest=$(python3 - "$manifest" "${digest%% *}" "$(stat -c %s -- "$system")" "$reuse" <<'PY'
import json
import pathlib
import sys

media = json.loads(pathlib.Path(sys.argv[1]).read_text())
if media.get("systemSha256") != sys.argv[2]:
    sys.exit("OpenHarmony system disk does not match its media manifest")
media["systemBytes"] = int(sys.argv[3])
media["reuseInstalledSystem"] = bool(sys.argv[4])
print(json.dumps(media, indent=2))
PY
)

mkdir -- "$stage"
bash "$root/runtime/frontend/stage-sources.sh" \
    --source="${HONGYUN_STAGE_SOURCE:-tree}" --stage="$stage" hongyun
entry="$stage/hongyun/entry"
bash "$root/runtime/worker/stage-execution.sh" --worker="$worker" --execution=gadget \
    --manifest="$entry/src/main/module.json5" --record="$stage/hongyun-execution.txt"
install -D -m 644 -- "$kernel" "$entry/libs/arm64-v8a/libuml_kernel_image.so"
install -D -m 644 -- "$worker" "$entry/libs/arm64-v8a/libuml_shell_worker.so"
raw="$entry/src/main/resources/rawfile"
install -d -m 755 -- "$raw"
if [[ -z $reuse ]]; then
    cp --reflink=auto --sparse=always -- "$system" "$raw/"
fi
install -m 644 -- "$initramfs" "$seed" "$raw/"
printf '%s\n' "$packed_manifest" > "$raw/hongyun-media.json"
sha256sum -- "$kernel" "$worker" "$system" "$initramfs" "$seed" "$manifest" > "$stage/inputs.sha256"
