#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Stage the Ulix Debian Xfce desktop HAP sources.
#
# Usage:
#   bash ulix/scripts/stage.sh NEW_STAGE VMLINUX WORKER_SO DISK_GZ
#
# NEW_STAGE        New directory that receives a complete Ulix HAP project
# VMLINUX          Desktop kernel ELF
# WORKER_SO        Paired gadget worker (no JIT unless ULIX_STAGE_EXECUTION=jit)
# DISK_GZ          Debian root disk seed (GPT, ext4 root on the first partition)
#
# Set ULIX_STAGE_EXECUTION=jit for a JIT worker; the shared stage-execution
# helper checks the worker marker, adds the writable-code permission and
# writes ulix-execution.txt.
# Set ULIX_STAGE_SOURCE=tree to stage the working tree (including uncommitted
# changes) instead of the HEAD archive; the default stages HEAD.
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s NEW_STAGE VMLINUX WORKER_SO DISK_GZ\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
stage=$1
kernel=$(realpath -- "$2")
worker=$(realpath -- "$3")
disk=$(realpath -- "$4")
readelf_bin=${READELF:-readelf}
bash "$root/kernel/mainline-6.18/check-shell-pair.sh" "$kernel" "$worker" \
    --guest=arm64 "--renderer=${ULIX_STAGE_RENDERER:-venus}" --native-buffer-image --input=absolute-pointer
# The guest mounts the shared Download folder through hostfs slot 0; a kernel
# built without the capability cannot consume the directory descriptor.
if ! grep -Fxq 'hostfs=1' "$(dirname -- "$kernel")/vmlinux.contract"; then
    printf 'Ulix requires the hostfs kernel capability for the shared folder: %s\n' "$kernel" >&2
    exit 1
fi
if ! "$readelf_bin" -W --dyn-syms "$worker" | grep -w 'UmlWorkerRun' >/dev/null; then
    printf 'Ulix requires a worker with the typed session entry\n' >&2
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
bash "$root/runtime/frontend/stage-sources.sh" --source="${ULIX_STAGE_SOURCE:-head}" \
    --stage="$stage" ulix
size_mib=$(cat "$stage/ulix/guest/disk-size-mib")
python3 "$root/tools/rootfs/sparse-disk.py" check "$disk" "$((size_mib << 20))"
entry="$stage/ulix/entry"
bash "$root/runtime/worker/stage-execution.sh" --worker="$worker" \
    --execution="${ULIX_STAGE_EXECUTION:-gadget}" \
    --manifest="$entry/src/main/module.json5" \
    --record="$stage/ulix-execution.txt"
if "$readelf_bin" -Wd "$worker" | grep 'NEEDED.*\[libEGL\.so\]' >/dev/null; then
    python3 -B - "$stage/ulix/AppScope/app.json5" <<'PY'
import json
from pathlib import Path
import sys

path = Path(sys.argv[1])
manifest = json.loads(path.read_text())
app = manifest["app"]
environments = [entry for entry in app.get("appEnvironments", []) if entry["name"] != "NEED_OPENGL"]
app["appEnvironments"] = [*environments, {"name": "NEED_OPENGL", "value": "1"}]
path.write_text(json.dumps(manifest, indent=2) + "\n")
PY
fi
install -D -m 644 "$kernel" "$entry/libs/arm64-v8a/libuml_kernel_image.so"
install -D -m 644 "$worker" "$entry/libs/arm64-v8a/libuml_shell_worker.so"
install -D -m 644 "$disk" "$entry/src/main/resources/rawfile/ulix-debian.img.gz"
sha256sum "$kernel" "$worker" "$disk" > "$stage/inputs.sha256"
