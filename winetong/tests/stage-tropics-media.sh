#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s PRODUCT_DXVK_MEDIA GEN_INIT_CPIO TROPICS_MSI NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
base=$(realpath -- "$1")
cpio=$(realpath -- "$2")
output=$(realpath -m -- "$4")
msiextract=${TROPICS_MSIEXTRACT:-msiextract}
cc=${WINETONG_CTL_CC:-cc}
swapchain=${WINETONG_TROPICS_SWAPCHAIN:-0}
msaa_query=${WINETONG_TROPICS_MSAA_QUERY:-0}
msaa_query_trial=${WINETONG_TROPICS_MSAA_QUERY_TRIAL:-0}
manifest="$tests/../graphics/dxvk/release-2.6.2.sha256"

if [[ $msaa_query == 1 && $swapchain != 1 ]]; then
    printf 'MSAA launch acceptance requires WINETONG_TROPICS_SWAPCHAIN=1.\n' >&2
    exit 2
fi
if [[ $msaa_query_trial == 1 && $msaa_query != 1 ]]; then
    printf 'MSAA trial requires WINETONG_TROPICS_MSAA_QUERY=1.\n' >&2
    exit 2
fi
(cd "$base" && sha256sum -c SHA256SUMS)
(cd "$base/ramdisk/dxvk" && sha256sum -c "$manifest")
[[ $(cat "$base/ramdisk/dxvk/enabled") == 1 ]]
if [[ $swapchain != 1 ]]; then
    installer=$(realpath -- "$3")
    printf '%s  %s\n' 844e70714274105172086c21910a930ba56d50c167f85e9f4888279f89535116 "$installer" |
        sha256sum -c -
fi

mkdir -- "$output"
cp -a -- "$base/ramdisk" "$base/packages.tsv" "$output/"
ln -s -- "$base/winetong-ubuntu-amd64.img.gz" "$output/winetong-ubuntu-amd64.img.gz"
ramdisk="$output/ramdisk"

# Optional probes and mode selectors must come from the current boot media.
sed -i '/^if \[ -d \/payload \]; then$/i\mkdir -p /newroot/run \&\& mount -t tmpfs -o mode=0755 tmpfs /newroot/run || fail "cannot mount the diagnostic runtime directory"' "$ramdisk/init"
grep -Fq 'mount -t tmpfs -o mode=0755 tmpfs /newroot/run' "$ramdisk/init"

if [[ $swapchain == 1 ]]; then
    mkdir -- "$ramdisk/tropics"
    for bits in 32 64; do
        if [[ $bits == 32 ]]; then
            pe_cc=${WINETONG_PE32_CC:-i686-w64-mingw32-clang}
        else
            pe_cc=${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}
        fi
        "$pe_cc" -O2 -s -std=c11 -Wall -Wextra -Werror "$tests/d3d-swapchain-probe.c" \
            -o "$ramdisk/tropics/swapchain$bits.exe" -ld3d9 -ld3d11 -luuid -luser32
        if [[ ${WINETONG_TROPICS_XFB_INDIRECT:-0} == 1 ]]; then
            "$pe_cc" -O2 -s -std=c11 -Wall -Wextra -Werror "$tests/d3d11-stream-probe.c" \
                -o "$ramdisk/tropics/stream$bits.exe" -ld3d11 -ld3dcompiler
        fi
        if [[ ${WINETONG_TROPICS_QUERY_ABI:-0} == 1 ]]; then
            "$pe_cc" -O2 -s -std=c11 -Wall -Wextra -Werror "$tests/d3d-query-abi-probe.c" \
                -o "$ramdisk/tropics/query-abi$bits.exe" -ld3d10 -ld3d11
        fi
        if [[ $msaa_query == 1 ]]; then
            "$pe_cc" -O2 -s -std=c11 -Wall -Wextra -Werror "$tests/d3d-msaa-query-probe.c" \
                -o "$ramdisk/tropics/msaa-query$bits.exe" -ld3d11 -ld3dcompiler -ldxguid
        fi
    done
    file -b "$ramdisk/tropics/swapchain32.exe" | grep -q 'PE32 executable.*Intel 80386'
    file -b "$ramdisk/tropics/swapchain64.exe" | grep -q 'PE32+ executable.*x86-64'
    if [[ $msaa_query == 1 ]]; then
        file -b "$ramdisk/tropics/msaa-query32.exe" | grep -q 'PE32 executable.*Intel 80386'
        file -b "$ramdisk/tropics/msaa-query64.exe" | grep -q 'PE32+ executable.*x86-64'
    fi
else
    mkdir -- "$output/extracted"
    "$msiextract" -C "$output/extracted" "$installer"
    mv -- "$output/extracted/Program Files/Unigine/Tropics" "$ramdisk/tropics"
    rmdir -- "$output/extracted/Program Files/Unigine" "$output/extracted/Program Files" "$output/extracted"
    file -b "$ramdisk/tropics/Tropics.exe" | grep -q 'PE32 executable.*Intel 80386'
fi
if [[ -n ${WINETONG_TROPICS_D3D9_PROBE_DIR:-} ]]; then
    probes=$WINETONG_TROPICS_D3D9_PROBE_DIR
    file -b "$probes/d3d9-probe32.exe" | grep -q 'PE32 executable.*Intel 80386'
    file -b "$probes/d3d9-probe64.exe" | grep -q 'PE32+ executable.*x86-64'
    install -m 0644 -- "$probes/d3d9-probe32.exe" "$probes/d3d9-probe64.exe" "$ramdisk/tropics/"
fi

"$cc" -O2 -s -static -std=c11 -Wall -Wextra -Werror \
    -I "$tests/../guest/ctl" -I "$tests/../../runtime/session" \
    "$tests/dxvk-app-launch.c" -o "$ramdisk/tropics-launch"
file -b "$ramdisk/tropics-launch" | grep -q 'ELF 64-bit.*x86-64.*statically linked'
install -m 0755 -- "$tests/../guest/wine-session" "$ramdisk/wine-session"
install -m 0755 -- "$tests/tropics-profile.sh" "$ramdisk/tropics-run"
sed -i '\@^\(dir\|file\) /payload/usr/local/libexec/winetong-exec-probe\([ /]\)@d;\@^file /payload/run/winetong-diagnostics\.sh @d' "$ramdisk/files"

fixture=/payload/run/winetong-tropics-fixture
if ! grep -q '^dir /payload/run ' "$ramdisk/files"; then
    printf 'dir /payload/run 0755 0 0\n' >> "$ramdisk/files"
fi
printf 'file /payload/run/winetong-diagnostics.sh tropics-run 0755 0 0\n' >> "$ramdisk/files"
printf 'dir %s 0755 0 0\n' "$fixture" >> "$ramdisk/files"
if [[ $msaa_query_trial == 1 ]]; then
    cat > "$ramdisk/tropics-msaa-wine" <<'SH'
#!/bin/sh
# Preserve the product renderer settings and opt into the candidate query path.
VN_DEBUG="$VN_DEBUG,compute_statistics,vertex_replay,geometry_output,clipping_input,clipping_output"
export VN_DEBUG="$VN_DEBUG,ordered_submit,ordered_record,ordered_batch,tess_execution,msaa_secondary_replay"
exec wine "$@"
SH
    printf 'file %s/msaa-wine tropics-msaa-wine 0755 0 0\n' "$fixture" >> "$ramdisk/files"
fi
mode=default
if [[ $swapchain == 1 ]]; then
    mode=swapchain
elif [[ -n ${WINETONG_TROPICS_RENDERER:-} ]]; then
    case $WINETONG_TROPICS_RENDERER in
        direct3d9|direct3d10|direct3d11) mode=$WINETONG_TROPICS_RENDERER ;;
        *) printf 'unsupported Tropics renderer: %s\n' "$WINETONG_TROPICS_RENDERER" >&2; exit 2 ;;
    esac
elif [[ ${WINETONG_TROPICS_TRACE_PIPELINE:-0} == 1 ]]; then
    mode=trace-pipeline
elif [[ ${WINETONG_TROPICS_COMPARE_BACKENDS:-0} == 1 ]]; then
    mode=compare-backends
fi
if [[ ${WINETONG_TROPICS_FULLSCREEN_REOPEN:-0} == 1 ]]; then
    case $mode in
        default|direct3d9|direct3d10|direct3d11) mode=$mode-reopen ;;
        *) printf 'fullscreen reopen requires the default or a single renderer\n' >&2; exit 2 ;;
    esac
fi
printf '%s\n' "$mode" > "$ramdisk/tropics-mode"
printf 'file %s/mode tropics-mode 0644 0 0\n' "$fixture" >> "$ramdisk/files"
if [[ -n ${WINETONG_TROPICS_FORMAT_PROBE:-} ]]; then
    file -b "$WINETONG_TROPICS_FORMAT_PROBE" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 -- "$WINETONG_TROPICS_FORMAT_PROBE" "$ramdisk/rgba4-probe"
    printf 'file %s/rgba4-probe rgba4-probe 0755 0 0\n' "$fixture" >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_TROPICS_FORMAT_SAMPLE_DIR:-} ]]; then
    formats=$WINETONG_TROPICS_FORMAT_SAMPLE_DIR
    file -b "$formats/venus-rgba4-sample" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 -- "$formats/venus-rgba4-sample" "$ramdisk/rgba4-sample"
    install -m 0644 -- "$formats/venus-rgba4-sample.spv" "$ramdisk/rgba4-sample.spv"
    printf 'file %s/rgba4-sample rgba4-sample 0755 0 0\n' "$fixture" >> "$ramdisk/files"
    printf 'file %s/rgba4-sample.spv rgba4-sample.spv 0644 0 0\n' "$fixture" >> "$ramdisk/files"
fi

python3 - "$ramdisk" "$fixture" <<'PY'
from pathlib import Path
import sys

root = Path(sys.argv[1])
app = root / "tropics"
fixture = sys.argv[2]
with (root / "files").open("a") as manifest:
    manifest.write(f"file {fixture}/launch tropics-launch 0755 0 0\n")
    for path in [app, *sorted(app.rglob("*"))]:
        source = path.relative_to(root).as_posix()
        suffix = path.relative_to(app).parts
        target = "/".join((fixture, "app", *suffix))
        if path.is_symlink() or any(ch.isspace() for ch in source):
            raise ValueError(f"unsupported fixture path: {source}")
        if path.is_dir():
            manifest.write(f"dir {target} 0755 0 0\n")
        elif path.is_file():
            manifest.write(f"file {target} {source} 0644 0 0\n")
        else:
            raise ValueError(f"unsupported fixture entry: {source}")
PY

(cd "$ramdisk" && "$cpio" -t 0 files) | gzip -n > "$output/winetong-initramfs.cpio.gz"
(cd "$output" && sha256sum winetong-initramfs.cpio.gz winetong-ubuntu-amd64.img.gz > SHA256SUMS)
