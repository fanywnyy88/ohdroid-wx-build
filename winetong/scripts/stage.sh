#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Set WINETONG_STAGE_EXECUTION=gadget|fex to require a worker backend; the
# default auto uses the worker marker. The shared stage-execution helper adds
# the writable-code permission for FEX and writes x86-engine.txt.
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s NEW_STAGE_DIR VMLINUX WORKER_SO WINETONG_MEDIA_DIR\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
stage=$(realpath -m -- "$1")
kernel=$(realpath -- "$2")
worker=$(realpath -- "$3")
media=$(realpath -- "$4")
disk="$media/winetong-ubuntu-amd64.img.gz"
readelf_bin=${READELF:-readelf}

wine_version=$(sed -n 's/^winehq-stable:amd64=//p' "$root/winetong/guest/packages.txt")
if ! awk -F '\t' -v version="$wine_version" '
    $1 == "wine-stable" && $2 == "amd64" && $3 == version { wine = 1 }
    $2 == "amd64" { amd64[$1] = 1 }
    { installed[$1] = 1 }
    END {
        exit !(wine &&
            installed["seatd"] && installed["weston"] && installed["xwayland"] &&
            amd64["gstreamer1.0-plugins-base"] && amd64["gstreamer1.0-plugins-good"] &&
            amd64["gstreamer1.0-libav"] &&
            !installed["xserver-xorg-core"] &&
            !installed["wine"] && !installed["wine64"] && !installed["libwine"])
    }
' "$media/packages.tsv"; then
    printf 'WineTong media requires WineHQ Wine %s, Weston, XWayland, seatd and the GStreamer base, good and libav plugins\n' "$wine_version" >&2
    exit 1
fi

pair_options=(--guest=x86_64)
if [[ -f "$media/dxvk-release" ]]; then
    pair_options+=(--renderer=venus --native-buffer-image)
fi
bash "$root/kernel/mainline-6.18/check-shell-pair.sh" "$kernel" "$worker" "${pair_options[@]}"
if ! grep -Fxq 'hostfs=1' "$(dirname -- "$kernel")/vmlinux.contract"; then
    printf 'WineTong requires the shared HostFS capability: %s\n' "$kernel" >&2
    exit 1
fi
for image in "$kernel" "$worker"; do
    headers=$("$readelf_bin" -Whld "$image")
    grep -q 'Machine:.*AArch64' <<<"$headers"
    if grep -Eq 'DT_TEXTREL|\(TEXTREL\)|^[[:space:]]+LOAD.*RWE|^[[:space:]]+GNU_STACK.*RWE' <<<"$headers"; then
        printf 'unsupported executable mapping or relocation in %s\n' "$image" >&2
        exit 1
    fi
done
sections=$("$readelf_bin" -WS "$worker")
grep -q '\.text\.uml_x86_gadgets .* AX ' <<<"$sections"
if ! "$readelf_bin" -W --dyn-syms "$worker" | grep -w 'UmlWorkerRun' >/dev/null; then
    printf 'WineTong requires a worker with the typed session entry\n' >&2
    exit 1
fi
# The direct-root media contract is one disk archive. A leftover initramfs or
# ramdisk entry means the media predates the direct-root boot and cannot be
# consumed here.
if [[ $(grep -c '' "$media/SHA256SUMS") -ne 1 ]] ||
    ! grep -Eqx '[0-9a-f]{64}  winetong-ubuntu-amd64\.img\.gz' "$media/SHA256SUMS"; then
    printf 'WineTong media SHA256SUMS must contain only winetong-ubuntu-amd64.img.gz: %s\n' \
        "$media/SHA256SUMS" >&2
    exit 1
fi
(cd "$media" && sha256sum -c SHA256SUMS)
# Build manifest values (winetong-build.json): the four facts the About page
# reports, each read from a build input record — no runtime inference and no
# timestamps (identical inputs keep identical builds). engine comes from the
# worker scan above; the other three:
#   ubuntu_series   the media's recorded package inventory (packages.tsv).
#                   Security/update rebuilds carry the target series in their
#                   version suffix ("~26.04.1", "ubuntu0.26.04.4"); every
#                   marker in the inventory must agree. An inventory without
#                   markers or with mixed markers fails the stage instead of
#                   guessing a series (the guest image filename is never
#                   parsed).
#   media_sha256_16 first 16 hex digits of the packaged disk entry in
#                   SHA256SUMS (verified by the check above).
#   worker          tag of the worker input path: the directory name
#                   build-product.sh selects (e.g. product-worker-t1-cleanup)
#                   without the shared product-worker- prefix.
series_variants=$(awk -F '\t' '{ print $3 }' "$media/packages.tsv" |
    grep -oE '(~|ubuntu0\.)[0-9]{2}\.[0-9]{2}\.[0-9]+$' |
    sed -E 's/^(~|ubuntu0\.)//; s/\.[0-9]+$//' |
    sort -u || true)
if [[ -z "$series_variants" ]] || (( $(grep -c '' <<<"$series_variants") != 1 )); then
    printf 'WineTong media packages.tsv carries no single Ubuntu series marker: %s\n' \
        "${series_variants:-<none>}" >&2
    exit 1
fi
ubuntu_series=$(head -n 1 <<<"$series_variants")
if ! [[ "$ubuntu_series" =~ ^[0-9]{2}\.[0-9]{2}$ ]]; then
    printf 'unexpected Ubuntu series marker in media packages.tsv: %s\n' "$ubuntu_series" >&2
    exit 1
fi
disk_sum=$(awk '$2 == "winetong-ubuntu-amd64.img.gz" { print $1 }' "$media/SHA256SUMS")
if ! [[ "$disk_sum" =~ ^[0-9a-f]{64}$ ]]; then
    printf 'media SHA256SUMS has no usable winetong-ubuntu-amd64.img.gz entry\n' >&2
    exit 1
fi
worker_tag=$(basename -- "$(dirname -- "$worker")")
worker_tag=${worker_tag#product-worker-}
if ! [[ "$worker_tag" =~ ^[A-Za-z0-9._-]{1,64}$ ]]; then
    printf 'cannot derive a build-manifest worker tag from the worker input path: %s\n' \
        "$worker" >&2
    exit 1
fi
disk_size_mib=$(<"$root/winetong/guest/disk-size-mib")
unpacked_size=$(gzip -dc "$disk" | wc -c)
if (( unpacked_size != (disk_size_mib << 20) )); then
    printf 'WineTong disk size does not match the WineTong configuration\n' >&2
    exit 1
fi

mkdir -- "$stage"
bash "$root/runtime/frontend/stage-sources.sh" --source="${WINETONG_STAGE_SOURCE:-head}" --stage="$stage" winetong
entry="$stage/winetong/entry"
bash "$root/runtime/worker/stage-execution.sh" --worker="$worker" \
    --execution="${WINETONG_STAGE_EXECUTION:-auto}" \
    --manifest="$entry/src/main/module.json5" \
    --record="$stage/x86-engine.txt"
engine=$(cat "$stage/x86-engine.txt")
if grep -q 'NEEDED.*\[libEGL\.so\]' <<<"$headers"; then
    python3 -B - "$stage/winetong/AppScope/app.json5" <<'PY'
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
install -D -m 0644 "$kernel" "$entry/libs/arm64-v8a/libuml_kernel_image.so"
install -D -m 0644 "$worker" "$entry/libs/arm64-v8a/libuml_shell_worker.so"
install -D -m 0644 "$disk" "$entry/src/main/resources/rawfile/winetong-ubuntu-amd64.img.gz"
# Build manifest: the stage record beside x86-engine.txt and the same bytes
# installed into the rawfile for the app to read. Written from the validated
# values above; python3 re-checks the bytes against them so a quoting slip
# cannot ship silently.
printf '{\n  "engine": "%s",\n  "ubuntu_series": "%s",\n  "media_sha256_16": "%s",\n  "worker": "%s"\n}\n' \
    "$engine" "$ubuntu_series" "${disk_sum:0:16}" "$worker_tag" > "$stage/winetong-build.json"
python3 - "$stage/winetong-build.json" \
    "$engine" "$ubuntu_series" "${disk_sum:0:16}" "$worker_tag" <<'PY'
import json
import sys

fields = ("engine", "ubuntu_series", "media_sha256_16", "worker")
with open(sys.argv[1], encoding="utf-8") as fh:
    manifest = json.load(fh)
assert list(manifest) == list(fields), manifest
assert all(manifest[name] == value for name, value in zip(fields, sys.argv[2:])), manifest
PY
install -D -m 0644 "$stage/winetong-build.json" \
    "$entry/src/main/resources/rawfile/winetong-build.json"
if [[ ${UML_OHOS_HOSTFS_PROBE:-0} == 1 ]]; then
    printf 'HostFS probe\n' > "$entry/src/main/resources/rawfile/winetong-hostfs-probe.txt"
fi
case ${WINETONG_D3D_RENDERERS:-0} in
    0) ;;
    1|2) printf '%s\n' "$WINETONG_D3D_RENDERERS" > "$entry/src/main/resources/rawfile/winetong-d3d-renderers.txt" ;;
    *) printf 'invalid WINETONG_D3D_RENDERERS\n' >&2; exit 1 ;;
esac
if [[ -f "$media/dxvk-release" ]]; then
    install -m 0644 "$media/dxvk-release" "$entry/src/main/resources/rawfile/winetong-dxvk-release.txt"
fi
sha256sum "$kernel" "$worker" "$disk" > "$stage/inputs.sha256"
