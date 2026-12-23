#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s GPU_PRODUCT_MEDIA GEN_INIT_CPIO NEW_MEDIA\n' "$0" >&2
    exit 2
fi

tests=$(cd -- "$(dirname -- "$0")" && pwd -P)
base=$(realpath -e -- "$1")
cpio=$(realpath -e -- "$2")
out=$(realpath -m -- "$3")
(cd "$base" && sha256sum -c SHA256SUMS)
test -f "$base/ramdisk/winetong-venus.json"
mkdir -- "$out"
cp -r -- "$base/ramdisk" "$out/ramdisk"
cp -- "$base/packages.tsv" "$out/"
ln -s -- "$base/winetong-ubuntu-amd64.img.gz" "$out/"

ramdisk=$out/ramdisk
# The generic disk init copies payload files but leaves unrelated files in
# place. Put every diagnostic in a per-boot tmpfs, including mode selectors.
sed -i '/^if \[ -d \/payload \]; then$/i\mkdir -p /newroot/run \&\& mount -t tmpfs -o mode=0755 tmpfs /newroot/run || fail "cannot mount the diagnostic runtime directory"' "$ramdisk/init"
grep -Fq 'mount -t tmpfs -o mode=0755 tmpfs /newroot/run' "$ramdisk/init"
"${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}" -O2 -s -std=c11 -Wall -Wextra -Werror \
    -o "$ramdisk/d3d9-probe64.exe" "$tests/d3d9-probe.c" -ld3d9
"${WINETONG_PE32_CC:-i686-w64-mingw32-clang}" -O2 -s -std=c11 -Wall -Wextra -Werror \
    -o "$ramdisk/d3d9-probe32.exe" "$tests/d3d9-probe.c" -ld3d9
file -b "$ramdisk/d3d9-probe64.exe" | grep -Eq '^PE32\+.*x86-64'
file -b "$ramdisk/d3d9-probe32.exe" | grep -Eq '^PE32 .*Intel 80386'

if [[ ${WINETONG_D3D9_FOCUS_WOW64:-0} == 1 ]]; then
    "${WINETONG_PE32_CC:-i686-w64-mingw32-clang}" -O2 -s -std=c11 -Wall -Wextra -Werror \
        -o "$ramdisk/wow64-thread.exe" "$tests/wow64-thread-probe.c"
    file -b "$ramdisk/wow64-thread.exe" | grep -Eq '^PE32 .*Intel 80386'
fi

cat > "$ramdisk/run-d3d9" <<'SH'
#!/bin/sh
set -eu
probe_dir=/run/winetong-d3d9
trial=$(mktemp -d "$WINEPREFIX/drive_c/.winetong-d3d9.XXXXXX")
trap 'rm -rf -- "$trial"' EXIT
cp "$probe_dir/d3d9-probe64.exe" "$probe_dir/d3d9-probe32.exe" "$trial/"

run_case() (
    bits=$1 backend=$2 variant=$3 mode=$4
    status=0
    export WINE_D3D_CONFIG="renderer=$backend"
    unset LIBGL_ALWAYS_SOFTWARE VK_DRIVER_FILES
    if [ "$variant" = serial ]; then
        export WINE_D3D_CONFIG="$WINE_D3D_CONFIG,csmt=0"
    fi
    if [ "$variant" = software ]; then
        if [ "$backend" = gl ]; then
            export LIBGL_ALWAYS_SOFTWARE=1
        else
            export VK_DRIVER_FILES="$probe_dir/lvp_icd.json"
        fi
    elif [ "$backend" = vulkan ]; then
        export VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json
    fi
    printf 'WINETONG_D3D9_START bits=%s backend=%s variant=%s mode=%s\n' "$bits" "$backend" "$variant" "$mode"
    set -- wine "C:\\$(basename "$trial")\\d3d9-probe$bits.exe" "$mode"
    if [ "$variant" = trace ]; then
        export WINEDEBUG='fixme-all,+seh'
        timeout 60 "$probe_dir/strace" -fiy -e trace=%memory,clone,clone3,arch_prctl -e signal=SIGSEGV,SIGILL \
            -o "$trial/strace.log" "$@" || status=$?
        if [ -f "$trial/strace.log" ]; then
            awk -f "$probe_dir/fault-module.awk" "$trial/strace.log"
            grep -E 'SIGSEGV|SIGILL' "$trial/strace.log" | tail -12 || :
        fi
    elif [ "$mode" = bc ]; then
        timeout 40 "$@" > "$trial/wined3d-bc.log" 2>&1 || status=$?
        grep -E 'WINETONG_D3D9_(DEVICE|BC|RESULT|EXCEPTION)' "$trial/wined3d-bc.log" || :
        if ! grep -q 'WINETONG_D3D9_RESULT bits=64 status=0 frames=12 .*mode=bc missing=0' "$trial/wined3d-bc.log"; then
            if [ "$status" -eq 0 ]; then status=1; fi
        fi
    else
        timeout 40 "$@" || status=$?
    fi
    printf 'WINETONG_D3D9_EXIT bits=%s backend=%s status=%s variant=%s mode=%s\n' \
        "$bits" "$backend" "$status" "$variant" "$mode"
)

run_dxvk() (
    library=$1 driver=$2 mode=${3:-regular} bits=${4:-64}
    probe_argument=both
    limit=60
    dir="$trial/$library-$driver-$mode"
    mkdir -- "$dir"
    cp "$probe_dir/d3d9-probe$bits.exe" "$dir/"
    cp "$probe_dir/$library.dll" "$dir/d3d9.dll"
    win_dir="C:\\$(basename "$trial")\\$(basename "$dir")"
    export WINEDLLOVERRIDES='d3d9=n' DXVK_LOG_LEVEL=info DXVK_LOG_PATH=none
    export WINEDEBUG='-all,warn+vulkan,err+vulkan' VK_LOADER_DEBUG=error,warn VN_DEBUG=result
    unset WINE_D3D_CONFIG
    export VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json
    if [ "$driver" = lavapipe ]; then
        export VK_DRIVER_FILES="$probe_dir/lvp_icd.json"
    elif [ "$driver" = venus-d3d9-trial ]; then
        export VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=result,bcn_decode,d3d9_trial
        unset VK_LAYER_PATH VK_INSTANCE_LAYERS
    fi
    if [ "$mode" = api-dump ]; then
        export VK_LAYER_PATH="$probe_dir/layers" VK_INSTANCE_LAYERS=VK_LAYER_LUNARG_api_dump
        export VK_LUNARG_API_DUMP_FILE=true VK_LUNARG_API_DUMP_LOG_FILENAME="$dir/vk-api"
        export VK_LUNARG_API_DUMP_OUTPUT_FORMAT=text VK_LUNARG_API_DUMP_NO_ADDR=true
    elif [ "$mode" = validation ]; then
        export VK_LAYER_PATH="$probe_dir/layers" VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
    elif [ "$mode" = bcn ] || [ "$mode" = bcn-matrix ] || [ "$mode" = bcn-resources ]; then
        probe_argument=bc${mode#bcn}
        limit=100
        if [ "$driver" != venus-d3d9-trial ]; then
            export VK_LAYER_PATH="$probe_dir/bcn" VK_INSTANCE_LAYERS=VK_LAYER_BCN_BCnLayer
            export ENABLE_BCN_COMPUTE=1
            if [ "$mode" = bcn ]; then export WINETONG_D3D9_SINGLE_VIEWPORT=1; fi
            # Use the compute-to-buffer pipeline for both decode and GPU copy.
            export BCN_COMPUTE_IMAGE_VIEW=0
        fi
    elif [ "$mode" = bc ]; then
        probe_argument=bc
    fi
    printf 'WINETONG_DXVK_START library=%s driver=%s mode=%s bits=%s\n' "$library" "$driver" "$mode" "$bits"
    status=0
    log=$dir/wine.log
    timeout "$limit" wine "$win_dir\\d3d9-probe$bits.exe" "$probe_argument" > "$log" 2>&1 || status=$?
    if [ "$status" -eq 0 ]; then
        case "$mode" in
            bc|bcn) grep -q "WINETONG_D3D9_RESULT bits=$bits status=0 frames=12 .*mode=bc missing=0" "$log" || status=1 ;;
            bcn-matrix) grep -q "WINETONG_D3D9_RESULT bits=$bits status=0 frames=120 .*mode=bc-matrix missing=0" "$log" || status=1 ;;
            bcn-resources) grep -q "WINETONG_D3D9_RESULT bits=$bits status=0 frames=3 .*mode=bc-resources missing=0" "$log" || status=1 ;;
        esac
    fi
    # Report the verified result before forwarding detailed frame diagnostics to hilog.
    printf 'WINETONG_DXVK_EXIT library=%s driver=%s status=%d mode=%s bits=%s\n' "$library" "$driver" "$status" "$mode" "$bits"
    grep -E 'WINETONG_D3D9_(RESULT|EXCEPTION|DEVICE|TIMING)' "$log" || :
    if [ "$mode" != bcn-matrix ] || [ "$status" -ne 0 ]; then
        grep -E 'WINETONG_D3D9_BC|WINETONG_BCN_' "$log" || :
    fi
    grep -Ei 'DXVK: v|venus|maleoon|llvmpipe|vkCreateDevice|VK_ERROR_|VUID-|^err:|^ERROR|^WARNING|^\[error\]' \
        "$log" || :
    if [ "$mode" = api-dump ]; then
        if [ -s "$dir/vk-api.txt" ]; then
            awk -f "$probe_dir/summarize-vulkan-features.awk" "$dir/vk-api.txt"
        else
            printf 'WINETONG_VK_CREATE_NOT_CAPTURED\n'
        fi
    fi
)

run_d3d11() (
    mode=$1
    dir="$trial/d3d11-$mode"
    mkdir -- "$dir"
    cp "$probe_dir/d3d11/"*.dll "$probe_dir/d3d11/d3d11-device-probe.exe" "$dir/"
    win_dir="C:\\$(basename "$trial")\\$(basename "$dir")"
    export WINEDLLOVERRIDES='d3d11,dxgi=n' DXVK_LOG_LEVEL=info DXVK_LOG_PATH=none
    export VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json
    export WINEDEBUG='-all,warn+vulkan,err+vulkan' VK_LOADER_DEBUG=error,warn VN_DEBUG=result
    if [ "$mode" = bcn ]; then
        export VK_LAYER_PATH="$probe_dir/bcn" VK_INSTANCE_LAYERS=VK_LAYER_BCN_BCnLayer
        export ENABLE_BCN_COMPUTE=1 BCN_COMPUTE_IMAGE_VIEW=0
    fi
    status=0
    timeout 60 wine "$win_dir\\d3d11-device-probe.exe" > "$dir/wine.log" 2>&1 || status=$?
    grep -Ei 'WINETONG_D3D11_|feature level|not supported|missing|failed|venus|DXVK: v' "$dir/wine.log" || :
    if [ "$status" -eq 0 ]; then
        grep -q 'WINETONG_D3D11_RESULT status=0' "$dir/wine.log" || status=1
    fi
    printf 'WINETONG_D3D11_EXIT mode=%s status=%d\n' "$mode" "$status"
)

report_dxvk_stream_shader() (
    bits=$1 driver=$2 dir=$3
    shader=
    # DXVK 2.6.2 names each SO field xfbN. The same DXBC is also
    # instantiated as a visible GS in this test, without those fields.
    for candidate in "$dir"/spv/GS_*.spv; do
        [ -f "$candidate" ] && LC_ALL=C grep -aFq xfb1 "$candidate" || continue
        if [ -n "$shader" ]; then
            printf 'WINETONG_DXVK_GS_DUMP_ERROR bits=%s driver=%s reason=ambiguous-shader\n' "$bits" "$driver"
            return 1
        fi
        shader=$candidate
    done
    if [ -z "$shader" ] || ! grep -Eq 'DXVK: v2\.6\.2([[:space:]]|$)' "$dir/wine.log"; then
        printf 'WINETONG_DXVK_GS_DUMP_ERROR bits=%s driver=%s reason=missing-stock-shader\n' "$bits" "$driver"
        return 1
    fi
    size=$(wc -c < "$shader") || return 1
    [ "$size" -gt 20 ] && [ "$size" -le 16384 ] || return 1
    digest=$(sha256sum "$shader") || return 1
    base64 -w 640 "$shader" > "$dir/gs-base64" || return 1
    printf 'WINETONG_DXVK_GS_DUMP bits=%s driver=%s shader=%s size=%d sha256=%s\n' \
        "$bits" "$driver" "${shader##*/}" "$size" "${digest%% *}"
    sleep 0.2
    index=0
    while IFS= read -r chunk; do
        printf 'WINETONG_DXVK_GS_DUMP_CHUNK bits=%s driver=%s index=%d data=%s\n' "$bits" "$driver" "$index" "$chunk"
        index=$((index + 1))
        sleep 0.2
    done < "$dir/gs-base64"

    case "$driver" in
        venus) icd=venus-trial ;;
        lavapipe) icd=lvp_icd ;;
        *) return 1 ;;
    esac
    failed=0
    for route in native tess; do
        run_stream_records_case "$icd" "$route" "stock-$bits" "$shader" || failed=1
        run_stream_records_case "$icd" "$route" "stock-$bits" "$shader" --prefix16 || failed=1
    done
    run_stream_records_case "$icd" tess "stock-$bits-dxvk-state" "$shader" --prefix16 --dxvk-state || failed=1
    return "$failed"
)

run_msaa_query_trace() (
    trace_dir=$1 app=$2 app_mode=$3 trace_bits=$4
    export VK_LAYER_PATH="$probe_dir/layers" VK_INSTANCE_LAYERS=VK_LAYER_LUNARG_api_dump
    export VK_LUNARG_API_DUMP_FILE=true VK_LUNARG_API_DUMP_LOG_FILENAME="$trace_dir/vk-api"
    export VK_LUNARG_API_DUMP_OUTPUT_FORMAT=text VK_LUNARG_API_DUMP_NO_ADDR=false
    trace_status=0
    timeout 65 wine "$app" "$app_mode" > "$trace_dir/wine-trace.log" 2>&1 || trace_status=$?
    printf 'WINETONG_D3D_MSAA_API_RUN bits=%s level=%s driver=lavapipe status=%d\n' "$trace_bits" "$app_mode" "$trace_status"
    grep -E '^WINETONG_D3D_MSAA_(QUERY|RESULT|ERROR) ' "$trace_dir/wine-trace.log" || :
    sleep 0.2

    api="$trace_dir/vk-api.txt"
    if [ ! -s "$api" ]; then api="$trace_dir/vk-api"; fi
    if [ ! -s "$api" ]; then api="$trace_dir/wine-trace.log"; fi
    summary="$trace_dir/query-trace.log"
    awk -f "$probe_dir/summarize-msaa-query.awk" "$api" > "$summary"
    if ! grep -q 'vkGetQueryPoolResults:' "$summary"; then
        printf 'WINETONG_D3D_MSAA_API_MISSING\n'
        return 1
    fi
    total=$(wc -l < "$summary")
    # Stay below the guest console's per-write limit and cap the complete report.
    line=1
    while [ "$line" -le "$total" ] && [ "$line" -le 120 ]; do
        sed -n "$line,$((line + 5))p" "$summary"
        line=$((line + 6))
        sleep 0.2
    done
    printf 'WINETONG_D3D_MSAA_API_DONE records=%d limit=120\n' "$total"
)

run_d3d11_control() (
    bits=$1 mode=$2 driver=${3:-lavapipe}
    pacing=${4:-paced}
    bench_round=${6:-}
    bench_profile=${5:-}
    dir="$trial/d3d11-$bits-$mode-$driver${4:+-$4}${5:+-$5}${6:+-$6}"
    exe=stream.exe
    probe_mode=$mode
    isolated=
    msaa_pixels=0
    if [ "$mode" = 11-multistream-indirect ] && [ "$#" -ge 4 ]; then
        isolated=$4
        export WINETONG_XFB_ISOLATED_CASE="$isolated"
    fi
    case "$mode" in
        blend|blend16|blend8|blend8-depth) exe=blend-order.exe ;;
        *-msaa-statistics) exe=msaa-query.exe ;;
        *-msaa-pixels)
            exe=msaa-query.exe
            probe_mode=${mode%-pixels}-statistics
            msaa_pixels=1
            msaa_disable=False
            msaa_tiler=False
            backing_samples=4
            case "$pacing" in
                native-4x) ;;
                native-1x-inline|native-1x-secondary)
                    msaa_disable=True
                    backing_samples=1
                    if [ "$pacing" = native-1x-secondary ]; then msaa_tiler=True; fi ;;
                *) return 2 ;;
            esac
            DXVK_CONFIG="d3d11.disableMsaa = $msaa_disable; dxvk.tilerMode = $msaa_tiler"
            export DXVK_CONFIG
            printf 'WINETONG_D3D_MSAA_CONTROL bits=%s level=%s route=%s requested_samples=4 backing_samples=%d dxvk_config=%s\n' \
                "$bits" "$mode" "$pacing" "$backing_samples" "$DXVK_CONFIG" ;;
    esac
    if [ "$mode" = 11-indirect ]; then exe=indirect.exe; fi
    if [ "$mode" = 11-present ]; then exe=present.exe; fi
    if [ "$mode" = 11.1-present ]; then
        exe=present.exe
        probe_mode=--11-1
        if [ -r "$probe_dir/d3d11-present-restart" ]; then
            probe_mode=--11-1-restart
        elif [ -r "$probe_dir/d3d11-present-indirect-restart" ]; then
            probe_mode=--11-1-indirect-restart
        elif [ -r "$probe_dir/d3d11-present-indirect" ]; then
            probe_mode=--11-1-indirect
        elif [ -r "$probe_dir/d3d11-present-indexed" ]; then
            probe_mode=--11-1-indexed
        elif [ -r "$probe_dir/d3d11-present-input" ]; then
            probe_mode=--11-1-input
        fi
    fi
    if [ "$mode" = 11-viewport ]; then exe=viewport.exe; fi
    if [ "$mode" = 11.1 ]; then exe=level-11-1.exe; fi
    if [ "$mode" = 11-logic ]; then
        exe=level-11-1.exe
        probe_mode=--logic
    fi
    case "$mode" in 11-tessellation*) exe=tessellation.exe ;; esac
    if [ "$mode" = 11-tessellation-statistics ]; then
        export WINETONG_TEST_DXVK_STATISTICS_FIELDS=1 WINETONG_TEST_DXVK_MIXED_STATISTICS=mixed
        export WINETONG_TEST_DXVK_INDIRECT_TESSELLATION=1
    elif [ "$mode" = 11-tessellation-compat ]; then
        export WINETONG_TEST_DXVK_TESS_COMPAT=1
    elif [ "$mode" = 11-tessellation-indirect ]; then
        export WINETONG_TEST_DXVK_INDIRECT_ONLY=1
    fi
    case "$mode" in 11-unlinked|11-unordered|11-direct) probe_mode=11 ;; esac
    mkdir -- "$dir"
    cp "$probe_dir/stream$bits/"*.dll "$probe_dir/stream$bits/$exe" "$dir/"
    win_dir="C:\\$(basename "$trial")\\$(basename "$dir")"
    export WINEDLLOVERRIDES='d3d10core,d3d11,dxgi=n' DXVK_LOG_LEVEL=info DXVK_LOG_PATH=none
    export VK_DRIVER_FILES="$probe_dir/lvp_icd.json" WINEDEBUG=-all
    if [ "$driver" = venus ] || [ "$driver" = venus-baseline ]; then
        export VK_DRIVER_FILES="$probe_dir/venus-trial.json"
        export VN_DEBUG=d3d9_trial,bcn_decode,blend_pipeline,no_gpl,result MESA_LOG_LEVEL=debug
        if [ "$driver" = venus-baseline ]; then
            VK_DRIVER_FILES="$probe_dir/venus-baseline.json"
        fi
        if [ "$probe_mode" = 11 ] && { [ -r "$probe_dir/xfb-position" ] || [ -r "$probe_dir/d3d11-multistream" ]; }; then
            if [ "$mode" != 11-unlinked ]; then VN_DEBUG="$VN_DEBUG,xfb_position"; fi
            if [ "$mode" != 11-unordered ]; then VN_DEBUG="$VN_DEBUG,xfb_order"; fi
        fi
        if [ -r "$probe_dir/d3d11-multistream" ] || [ -r "$probe_dir/d3d11-multistream-raster" ] ||
           [ -r "$probe_dir/d3d11-multistream-indirect" ]; then
            VN_DEBUG="$VN_DEBUG,xfb_streams"
            case "$probe_mode" in 11-multistream|11-multistream-raster|11-multistream-indirect)
                VN_DEBUG="$VN_DEBUG,xfb_position,xfb_order"
                ;;
            esac
        fi
        if [ -r "$probe_dir/d3d11-multistream-indirect" ]; then VN_DEBUG="$VN_DEBUG,xfb_indirect"; fi
        case "$mode" in
            11-indirect|11-present|11-tessellation*)
                VN_DEBUG="$VN_DEBUG,xfb_streams" ;;
            11-draw-auto*)
                VN_DEBUG="$VN_DEBUG,xfb_position,xfb_order,xfb_streams,xfb_indirect,viewport_remap" ;;
        esac
        case "$mode" in
            11-tessellation-statistics)
                VN_DEBUG="$VN_DEBUG,dxvk_statistics_probe,compute_statistics,vertex_replay,geometry_output,clipping_input,clipping_output,tess_statistics,tess_statistics_counter" ;;
            11-tessellation-indirect)
                VN_DEBUG="$VN_DEBUG,compute_statistics,ordered_submit,ordered_record,ordered_batch,tess_execution" ;;
            11-tessellation-compat|11-draw-auto-statistics|10.0-statistics|10.1-statistics)
                VN_DEBUG="$VN_DEBUG,compute_statistics,vertex_replay,geometry_output,clipping_input,clipping_output,ordered_submit,ordered_record,ordered_batch,tess_execution" ;;
            *-msaa-statistics|*-msaa-pixels)
                VN_DEBUG="$VN_DEBUG,xfb_position,xfb_order,xfb_streams,xfb_indirect,viewport_remap"
                if [ "$msaa_pixels" = 0 ]; then
                    VN_DEBUG="$VN_DEBUG,compute_statistics,vertex_replay,geometry_output,clipping_input,clipping_output,ordered_submit,ordered_record,ordered_batch,tess_execution,msaa_secondary_replay"
                fi ;;
        esac
        if [ "$mode" = 11-viewport ]; then VN_DEBUG="$VN_DEBUG,xfb_streams,viewport_remap"; fi
        case "$mode" in
            11.1|11-logic) VN_DEBUG="$VN_DEBUG,xfb_position,xfb_order,xfb_streams,viewport_remap" ;;
        esac
        if [ "$mode" = 11-logic ]; then VN_DEBUG="$VN_DEBUG,logic_op_tile"; fi
        if [ "$mode" = 11.1 ] && [ -r "$probe_dir/vertex-replay" ]; then
            VN_DEBUG="$VN_DEBUG,logic_op_tile,vertex_replay"
        fi
        if [ "$mode" = 11.1-present ]; then
            VN_DEBUG="$VN_DEBUG,xfb_position,xfb_order,xfb_streams,viewport_remap,logic_op_tile,vertex_replay"
        fi
        if [ -n "$bench_round" ]; then
            MESA_LOG_LEVEL=warn
            VN_DEBUG=d3d9_trial,bcn_decode,blend_pipeline,no_gpl,xfb_position,xfb_order,xfb_streams,xfb_indirect,viewport_remap
            if [ "$driver" = venus ]; then
                VN_DEBUG="$VN_DEBUG,compute_statistics,vertex_replay,geometry_output,clipping_input,clipping_output,ordered_submit,ordered_record,ordered_batch,tess_execution"
            fi
        fi
        case "$mode" in 11-direct|11-tessellation-direct) export VN_PERF=no_query_feedback ;; esac
    fi
    linked=0
    dump_stream=0
    if [ "$mode" = 10.1 ] && [ -r "$probe_dir/geometry-linked.spv" ]; then
        mkdir -- "$dir/spv"
        export DXVK_CONFIG='d3d11.rawStreamOutputPosition = True'
        export DXVK_SHADER_DUMP_PATH="$win_dir\\spv"
        linked=1
    elif [ "$mode" = 11-tessellation-compat ] && [ -r "$probe_dir/dxvk-stream-dump" ]; then
        mkdir -- "$dir/spv"
        export DXVK_SHADER_DUMP_PATH="$win_dir\\spv"
        dump_stream=1
    fi
    status=0
    log=$dir/wine.log
    printf 'WINETONG_D3D_STREAM_START bits=%s level=%s driver=%s\n' "$bits" "$mode" "$driver"
    if [ "$mode" = 11-present ] || [ "$mode" = 11.1-present ]; then
        : > "$log"
        set -- "$probe_mode"
        case "$pacing" in
            paced) ;;
            vsync) set -- "$@" --unpaced ;;
            immediate) set -- "$@" --unpaced --no-vsync ;;
            *) return 2 ;;
        esac
        if [ -n "$bench_round" ]; then
            set -- "$@" --warmup
            if [ "$bench_profile" = query ]; then set -- "$@" --pipeline-statistics; fi
            printf 'WINETONG_D3D11_PRESENT_BENCH bits=%s round=%s driver=%s workload=%s\n' \
                "$bits" "$bench_round" "$driver" "$bench_profile"
        fi
        printf 'WINETONG_D3D11_PRESENT_CASE driver=%s pacing=%s\n' "$driver" "$pacing"
        timeout 65 wine "$win_dir\\$exe" "$@" > "$log" 2>&1 &
        runner=$!
        # Print progress while the window is visible so a device capture can follow the first frame.
        printed=0
        while kill -0 "$runner" 2>/dev/null; do
            progress=$(grep '^WINETONG_D3D11_PRESENT_' "$log" || :)
            if [ -n "$progress" ]; then
                current=$(printf '%s\n' "$progress" | wc -l)
                if [ "$current" -gt "$printed" ]; then
                    printf '%s\n' "$progress" | tail -n "$((current - printed))"
                fi
                printed=$current
            fi
            sleep 0.25
        done
        wait "$runner" || status=$?
    elif [ "$msaa_pixels" = 1 ]; then
        timeout 65 wine "$win_dir\\$exe" "$probe_mode" --pixels-only > "$log" 2>&1 || status=$?
    else
        timeout 65 wine "$win_dir\\$exe" "$probe_mode" > "$log" 2>&1 || status=$?
    fi
    if [ "$mode" = 11-tessellation-compat ]; then
        # Guest console forwarding caps each chunk at 2 KiB. Put application
        # stream output and the pass count in their own short burst.
        grep -E '^WINETONG_D3D11_TESS_(SO |COMPAT |RESULT )|DXVK: v|^info:  (Virtio-GPU Venus|llvmpipe)' "$log" || :
        sleep 0.2
        grep -E '^WINETONG_D3D11_TESS_(FIELDS|SAMPLE) name=tri-visible' "$log" || :
        sleep 0.2
        grep '^WINETONG_D3D11_TESS_FIELDS name=tri-stream-' "$log" || :
        sleep 0.2
        for sample in tri-stream-direct tri-stream-direct-aligned; do
            if grep "^WINETONG_D3D11_TESS_SO_VERTEX name=$sample " "$log"; then sleep 0.2; fi
        done
        if [ "$dump_stream" = 1 ]; then
            report_dxvk_stream_shader "$bits" "$driver" "$dir" || status=1
        fi
    elif [ "${mode#*-msaa-}" != "$mode" ]; then
        # Keep each scene below the guest console's 2 KiB forwarding limit.
        grep -E '^WINETONG_D3D_MSAA_(DEVICE|ERROR) |DXVK: v|^info:  +(Virtio-GPU Venus|llvmpipe|d3d11\.disableMsaa|dxvk\.tilerMode)' "$log" || :
        for scene in strict without-depth without-stencil read-only; do
            sleep 0.2
            grep -E "^WINETONG_D3D_MSAA_(QUERY|PIXELS|PIXEL_ERROR) case=$scene " "$log" || :
        done
        sleep 0.2
        grep '^WINETONG_D3D_MSAA_RESULT ' "$log" || :
        if [ "$driver" = venus ] && [ "$status" -ne 0 ]; then
            for phase in secondary-route primary-begin execute query-begin descriptor publish query-reset query-read; do
                sleep 0.2
                grep -F "WINETONG_VENUS_MSAA_STATS phase=$phase " "$log" | tail -6 || :
            done
            grep -F 'WINETONG_VENUS_MSAA_STATS phase=query-batch ' "$log" | tail -48 |
                while IFS= read -r batch; do
                    sleep 0.05
                    printf '%s\n' "$batch"
                done
            sleep 0.2
            grep -E 'WINETONG_VENUS_ORDINARY |vkEndCommandBuffer|Failed to (begin|end) secondary command buffer|VUID-|VK_ERROR_' "$log" | tail -8 || :
        fi
    elif [ "$mode" = 11.1 ] || [ "$mode" = 11-logic ]; then
        grep -Ei 'WINETONG_D3D11_1_(DEVICE|ERROR|RESULT|VERTEX_UAV|LOGIC_RESULT)|WINETONG_VENUS_VERTEX_REPLAY|mismatch=[1-9]|DXVK: v|Maleoon|llvmpipe|VK_ERROR_' "$log" || :
    elif [ "$exe" = present.exe ]; then
        # Finish the last burst after Wine exits. Each presentation record is emitted once.
        awk -v printed="$printed" '
            /^WINETONG_D3D11_PRESENT_/ && printed > 0 { printed--; next }
            /^WINETONG_D3D11_PRESENT_|DXVK: (v|No adapters)|Maleoon|llvmpipe|VUID-|VK_ERROR_|^err:|^error:/ { print }
        ' "$log"
    else
        grep -Ei 'WINETONG_D3D(10|11)_|WINETONG_VENUS_DRAW_AUTO |Using feature level|DXVK: (v|No adapters)|Skipping:|geometryStreams|Maleoon|llvmpipe|dual-source|xfb (position linked|multistream pipeline|indirect (draw|render))|VUID-|VK_ERROR_|^err:|^error:' "$log" || :
    fi
    if [ "$status" -eq 0 ]; then
        case "$mode" in
            10|10.0|10.0-statistics|10.1-statistics)
                level=a100
                case "$mode" in 10.0*) level=a000 ;; esac
                grep -Fq "WINETONG_D3D10_DEVICE requested=$level actual=$level hr=00000000" "$log" &&
                    grep -Fq "WINETONG_D3D10_DRAW bits=$bits step=complete hr=00000000 pixels=4 match=1" "$log" || status=1
                case "$mode" in *-statistics)
                    grep -q "WINETONG_D3D10_QUERY_DRAW bits=$bits documented=64 reported=88 .*match=1" "$log" || status=1 ;;
                esac ;;
            blend|blend16|blend8|blend8-depth)
                grep -q "WINETONG_D3D11_BLEND_RESULT bits=$bits status=0" "$log" || status=1 ;;
            11|11-unlinked|11-unordered|11-direct)
                grep -q 'WINETONG_D3D11_STREAM_RESULT requested=b000 actual=b000 step=complete hr=00000000' "$log" || status=1 ;;
            11-multistream)
                grep -q "WINETONG_D3D11_MULTISTREAM_RESULT bits=$bits actual=b000 step=complete hr=00000000" "$log" || status=1 ;;
            11-multistream-indirect)
                grep -q "WINETONG_D3D11_MULTISTREAM_RESULT bits=$bits actual=b000 step=complete hr=00000000" "$log" || status=1
                if [ -n "$isolated" ]; then
                    grep -Fq "WINETONG_D3D11_MULTISTREAM_ISOLATED case=$isolated hr=00000000" "$log" || status=1
                else
                    grep -q 'WINETONG_D3D11_MULTISTREAM_CASE draw=indexed-indirect limited=0 append=0 step=compare hr=00000000' "$log" || status=1
                fi ;;
            11-indirect)
                grep -q "WINETONG_D3D11_INDIRECT_RESULT bits=$bits actual=b000 status=0 case=initial" "$log" &&
                    grep -q "WINETONG_D3D11_UAV_RESULT bits=$bits case=initial status=0" "$log" &&
                    grep -q "WINETONG_D3D11_UAV_RESULT bits=$bits case=recreated status=0" "$log" &&
                    grep -q "WINETONG_D3D11_LIFECYCLE_RESULT bits=$bits status=0 devices=4 parallel=2" "$log" || status=1 ;;
            11-viewport)
                grep -q 'WINETONG_D3D11_VIEWPORT_RESULT frames=3 differences=0' "$log" || status=1 ;;
            11-draw-auto*)
                if [ "$mode" = 11-draw-auto-statistics ]; then
                    statistics=1
                    grep -q 'WINETONG_D3D11_DRAW_AUTO_QUERY bytes=88 hr=00000000 .*match=1' "$log" || status=1
                else
                    statistics=0
                fi
                if [ "$driver" = venus ]; then
                    grep -Fq "WINETONG_VENUS_DRAW_AUTO converted native=0 statistics=$statistics" "$log" || status=1
                fi
                grep -Fq "WINETONG_D3D11_DRAW_AUTO bits=$bits statistics=$statistics hr=00000000" "$log" &&
                    grep -Fq 'WINETONG_D3D11_DRAW_AUTO_RASTER pixels=8 match=1' "$log" || status=1 ;;
            11.1)
                grep -q "WINETONG_D3D11_1_RESULT bits=$bits actual=b100 logic_uint=0 logic_unorm=0 vertex_uav=0" "$log" || status=1 ;;
            11-logic)
                grep -q "WINETONG_D3D11_1_LOGIC_RESULT bits=$bits actual=b000 logic_uint=0 logic_unorm=0" "$log" || status=1 ;;
            11-present|11.1-present)
                grep -q 'WINETONG_D3D11_PRESENT_RESULT status=0' "$log" || status=1
                if [ -n "$bench_round" ]; then
                    grep -q 'DXVK: v2.6.2$' "$log" &&
                    grep -q 'Virtio-GPU Venus (Maleoon 920)' "$log" || status=1
                fi ;;
            11-tessellation-statistics)
                grep -q "WINETONG_D3D11_TESS_RESULT bits=$bits actual=b000 status=0 passed=4" "$log" &&
                    grep -q 'WINETONG_D3D11_TESS_EMPTY hr=00000000 match=1' "$log" &&
                    grep -q 'WINETONG_D3D11_TESS_FIELDS name=tri-integer-mixed .*match=1' "$log" &&
                    grep -q 'WINETONG_D3D11_TESS_INDIRECT .*match=1' "$log" || status=1 ;;
            11-tessellation-compat)
                grep -Fq "WINETONG_D3D11_TESS_COMPAT bits=$bits cases=7 passed=7 match=1" "$log" || status=1 ;;
            *-msaa-statistics|*-msaa-pixels)
                api=11.0
                cases=4
                if [ "$probe_mode" = 10.1-msaa-statistics ]; then api=10.1; cases=3; fi
                case "$driver" in
                    venus) adapter='Virtio-GPU Venus' ;;
                    lavapipe) adapter=llvmpipe ;;
                esac
                grep -q 'DXVK: v2.6.2$' "$log" &&
                    grep -Fq "$adapter" "$log" &&
                    grep -Fq "WINETONG_D3D_MSAA_RESULT bits=$bits api=$api samples=4 targets=2 depth_stencil=d24s8 cases=$cases passed=$cases match=1 statistics=$((1 - msaa_pixels))" "$log" || status=1
                if [ "$msaa_pixels" = 1 ]; then
                    grep -Eq "^info: +d3d11\.disableMsaa = $msaa_disable$" "$log" &&
                        grep -Eq "^info: +dxvk\.tilerMode = $msaa_tiler$" "$log" &&
                        ! grep -q '^WINETONG_D3D_MSAA_QUERY ' "$log" || status=1
                fi ;;
            11-tessellation-indirect)
                grep -q "WINETONG_D3D11_TESS_RESULT bits=$bits actual=b000 status=0 .*mode=indirect" "$log" &&
                    grep -Fq 'WINETONG_D3D11_TESS_INDIRECT name=tri-integer-indirect instances=256 domain=4864 expected=4864 match=1' "$log" &&
                    grep -Fq 'WINETONG_D3D11_TESS_INDIRECT name=tri-fractional-odd-indirect instances=17 domain=459 expected=459 match=1' "$log" &&
                    grep -Fq 'WINETONG_D3D11_TESS_INDIRECT name=quad-fractional-even-indirect instances=19 domain=475 expected=475 match=1' "$log" &&
                    grep -Fq 'WINETONG_D3D11_TESS_INDIRECT name=isoline-integer-indirect instances=23 domain=460 expected=460 match=1' "$log" &&
                    grep -Fq 'WINETONG_D3D11_TESS_INDIRECT name=tri-integer-rounded-indirect instances=19 domain=1159 expected=1159 match=1' "$log" || status=1 ;;
            11-tessellation|11-tessellation-direct)
                grep -q "WINETONG_D3D11_TESS_RESULT bits=$bits actual=b000 status=0 passed=4" "$log" || status=1 ;;
            *) grep -q 'WINETONG_D3D11_STREAM_RESULT .*step=complete hr=00000000' "$log" || status=1 ;;
        esac
    fi
    if [ "$mode" = 11-tessellation-indirect ] && [ "$driver" = venus ]; then
        grep -F 'WINETONG_VENUS_TESSELLATION ' "$log" || :
        grep -Fq 'WINETONG_VENUS_TESSELLATION instances=256 batches=32 control=512 evaluation=4864 clip_input=6144 clip_output=6144' "$log" &&
        grep -Fq 'WINETONG_VENUS_TESSELLATION instances=17 batches=3 control=34 evaluation=459 clip_input=629 clip_output=629' "$log" &&
        grep -Fq 'WINETONG_VENUS_TESSELLATION instances=19 batches=3 control=38 evaluation=475 clip_input=608 clip_output=608' "$log" &&
        grep -Fq 'WINETONG_VENUS_TESSELLATION instances=23 batches=3 control=46 evaluation=460 clip_input=368 clip_output=368' "$log" &&
        grep -Fq 'WINETONG_VENUS_TESSELLATION instances=19 batches=3 control=38 evaluation=1159 clip_input=1824 clip_output=1824' "$log" ||
            status=1
    fi
    if [ "$mode" = 11-tessellation-compat ] && [ "$driver" = venus ]; then
        grep -E 'WINETONG_VENUS_TESSELLATION (geometry-(position=|capture-varying=)|app-stream |invalid-|pipeline-contract=|geometry-interface|recording-ineligible|query-ineligible)' \
            "$log" | tail -8 || :
        for draw in nonindexed-direct indexed-direct indexed-indirect; do
            grep -Fq "WINETONG_VENUS_QUEUE record-$draw" "$log" || status=1
        done
    fi
    if [ "$linked" -eq 1 ]; then
        for location in 0 2; do
            set -- "$dir"/spv/GS_*.xfb-position-"$location"-*.spv
            if [ "$#" -ne 1 ] || [ ! -s "$1" ]; then
                status=1
                printf 'WINETONG_D3D11_XFB_LINK bits=%s location=%s generated=0\n' "$bits" "$location"
            else
                printf 'WINETONG_D3D11_XFB_LINK bits=%s location=%s generated=1\n' "$bits" "$location"
            fi
        done
    fi
    if [ -n "$isolated" ]; then
        printf 'WINETONG_D3D11_XFB_ISOLATED_EXIT bits=%s case=%s status=%d driver=%s%s\n' \
            "$bits" "$isolated" "$status" "$driver" "${5:+ perf=$5}"
    fi
    if [ "$driver" = venus ] && [ "$status" -ne 0 ]; then
        case "$mode" in 10.0-statistics|10.1-statistics|11-draw-auto-statistics)
            sleep 0.2
            grep 'WINETONG_VENUS_ORDINARY ' "$log" | tail -8 || :
        esac
    fi
    printf 'WINETONG_D3D_STREAM_EXIT bits=%s level=%s status=%d driver=%s\n' "$bits" "$mode" "$status" "$driver"
    if [ "$msaa_pixels" = 1 ]; then
        printf 'WINETONG_D3D_MSAA_CONTROL_EXIT bits=%s level=%s route=%s status=%d\n' "$bits" "$mode" "$pacing" "$status"
    fi
    if [ "$status" -ne 0 ] && [ "$driver" = lavapipe ] &&
       [ -r "$probe_dir/summarize-msaa-query.awk" ] && [ ! -f "$trial/msaa-query-traced" ]; then
        case "$mode" in
            *-msaa-statistics)
                : > "$trial/msaa-query-traced"
                run_msaa_query_trace "$dir" "$win_dir\\$exe" "$probe_mode" "$bits" || : ;;
        esac
    fi
    if [ -n "$bench_round" ]; then return "$status"; fi
    case "$mode" in 10.0-statistics|10.1-statistics|11-tessellation-compat|11-draw-auto*|*-msaa-statistics|*-msaa-pixels) return "$status" ;; esac
)

run_vk_formats() (
    bits=$1 mode=$2
    export VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json
    if [ "$mode" = bcn ]; then
        export VK_LAYER_PATH="$probe_dir/bcn" VK_INSTANCE_LAYERS=VK_LAYER_BCN_BCnLayer
        export ENABLE_BCN_COMPUTE=1 BCN_COMPUTE_IMAGE_VIEW=0
    fi
    status=0
    log="$trial/formats-$bits-$mode.log"
    timeout 35 wine "C:\\$(basename "$trial")\\vulkan-format$bits.exe" > "$log" 2>&1 || status=$?
    printf 'WINETONG_VK_FORMAT_START bits=%s mode=%s\n' "$bits" "$mode"
    grep -Ei 'WINETONG_VK_FORMAT|error|failed' "$log" || :
    if [ "$status" -eq 0 ]; then
        grep -q "WINETONG_VK_FORMAT bits=$bits api=core" "$log" || status=1
        if [ "$mode" = bcn ]; then
            for api in legacy core khr; do
                grep -q "WINETONG_VK_FORMAT bits=$bits api=$api format=133 result=0 " "$log" || status=1
            done
        fi
    fi
    printf 'WINETONG_VK_FORMAT_EXIT bits=%s mode=%s status=%d\n' "$bits" "$mode" "$status"
)

run_vk_features() (
    status=0
    timeout 90 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json \
        "$probe_dir/venus-features" || status=$?
    printf 'WINETONG_VK_NATIVE_FEATURE_EXIT status=%d\n' "$status"
)

run_bcn_contract() (
    driver=$1
    mode=$2
    status=0
    export VK_DRIVER_FILES="$driver"
    if [ "$mode" = venus-blocks ]; then
        export VN_DEBUG=bcn_transfer
    elif [ "$mode" != native ]; then
        export VK_LAYER_PATH="$probe_dir/bcn" VK_INSTANCE_LAYERS=VK_LAYER_BCN_BCnLayer
        export ENABLE_BCN_COMPUTE=1 BCN_COMPUTE_IMAGE_VIEW=0
        if [ "$mode" = raw ]; then export BCN_RAW_TRANSFER=1; fi
    fi
    timeout 25 "$probe_dir/venus-bcn-contract" || status=$?
    printf 'WINETONG_BCN_CONTRACT_EXIT icd=%s mode=%s status=%d\n' "${driver##*/}" "$mode" "$status"
)

run_xfb_timing() (
    rendering=$1 query=$2 driver_order=$3 capture=$4
    status=0
    export VK_DRIVER_FILES="$probe_dir/venus-trial.json"
    export WINETONG_VK_XFB_QUERY="$query" WINETONG_VK_XFB_CASE="$capture"
    if [ "$rendering" = dynamic ]; then export WINETONG_VK_XFB_DYNAMIC=1; fi
    if [ "$driver_order" = ordered ]; then export VN_DEBUG=xfb_order; fi
    timeout 20 "$probe_dir/venus-stream-shaders" "$probe_dir/vertex.spv" \
        "$probe_dir/geometry-linked.spv" discard || status=$?
    printf 'WINETONG_VK_STREAM_TIMING rendering=%s query=%s order=%s case=%s status=%d\n' \
        "$rendering" "$query" "$driver_order" "$capture" "$status"
)

run_multistream() (
    driver=$1 mode=$2 limited=$3 input=$4
    attachments=${5:-0}
    status=0
    export VK_DRIVER_FILES="$driver"
    if [ "$limited" = 1 ]; then export WINETONG_VK_XFB_LIMITED=1; fi
    if [ "$attachments" = 1 ]; then export WINETONG_VK_XFB_ATTACHMENTS=1; fi
    geometry=xfb-multistream.geom
    if [ "$input" = triangles ]; then
        geometry=xfb-multistream-triangles.geom
        export WINETONG_VK_XFB_TRIANGLES=1
    fi
    if [ "$attachments" = 1 ] && [ -r "$probe_dir/xfb-multistream.frag.spv" ]; then
        geometry=xfb-multistream-raster.geom
        if [ "$input" = triangles ]; then geometry=xfb-multistream-raster-triangles.geom; fi
        export WINETONG_VK_XFB_RASTER_FRAGMENT="$probe_dir/xfb-multistream.frag.spv"
    fi
    scatter=-
    if [ "$mode" = tagged ]; then scatter="$probe_dir/xfb-scatter.spv"; fi
    if [ "$mode" = driver ]; then
        scatter=driver
        export VN_DEBUG=xfb_streams
        export WINETONG_XFB_NATIVE_VERTEX="$probe_dir/xfb-multistream-native.vert.spv"
    fi
    timeout 45 "$probe_dir/venus-multistream" "$probe_dir/xfb-multistream.vert.spv" \
        "$probe_dir/$geometry.spv" multistream "$scatter" || status=$?
    printf 'WINETONG_XFB_MULTISTREAM_EXIT icd=%s mode=%s limited=%s status=%d input=%s attachments=%s\n' \
        "${driver##*/}" "$mode" "$limited" "$status" "$input" "$attachments"
)

run_xfb_sequence() {
    status=0
    WINETONG_VK_XFB_SEQUENCE_PROFILE=$profile timeout 30 "$probe_dir/venus-xfb-sequence" \
        "$probe_dir/xfb-sequence.vert.spv" "$geom" indirect-sequence \
        "$probe_dir/xfb-sequence-args.comp.spv" "$scenario" || status=$?
    printf 'WINETONG_XFB_SEQUENCE_EXIT case=%s status=%d backend=%s profile=%s\n' \
        "$scenario" "$status" "$backend" "$profile"
}

if [ -x "$probe_dir/venus-xfb-sequence" ] && [ -r "$probe_dir/xfb-sequence-raster.geom.spv" ]; then
    export MESA_LOG_LEVEL=debug
    unset WINETONG_VK_XFB_SEQUENCE_NATIVE
    geom="$probe_dir/xfb-sequence-raster.geom.spv"
    export WINETONG_VK_XFB_RASTER_FRAGMENT="$probe_dir/xfb-sequence-raster.frag.spv"
    profile=raster
    backend=venus
    export VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=xfb_streams,xfb_indirect,no_gpl,result
    for scenario in split without-empty; do run_xfb_sequence; done
    unset VN_DEBUG
    if [ -r "$probe_dir/lvp_icd.json" ]; then
        backend=lavapipe
        export VK_DRIVER_FILES="$probe_dir/lvp_icd.json"
        for scenario in split without-empty; do run_xfb_sequence; done
    fi
    unset WINETONG_VK_XFB_RASTER_FRAGMENT
    printf 'WINETONG_XFB_SEQUENCE_DONE\n'
elif [ -x "$probe_dir/venus-xfb-sequence" ] && [ -r "$probe_dir/xfb-layout" ]; then
    export MESA_LOG_LEVEL=debug VN_DEBUG=xfb_streams,xfb_indirect,no_gpl,result
    unset WINETONG_VK_XFB_SEQUENCE_NATIVE
    geom="$probe_dir/xfb-sequence.geom.spv"
    for backend in venus-baseline venus-trial; do
        export VK_DRIVER_FILES="$probe_dir/$backend.json"
        for profile in default render-limits dynamic-stride counters dxvk; do
            for scenario in split without-empty; do run_xfb_sequence; done
        done
    done
    unset VN_DEBUG
    if [ -r "$probe_dir/lvp_icd.json" ]; then
        backend=lavapipe profile=dxvk
        export VK_DRIVER_FILES="$probe_dir/lvp_icd.json"
        for scenario in split without-empty; do run_xfb_sequence; done
    fi
    printf 'WINETONG_XFB_SEQUENCE_DONE\n'
elif [ -x "$probe_dir/venus-xfb-sequence" ]; then
    export MESA_LOG_LEVEL=debug
    for backend in venus native lavapipe; do
        unset WINETONG_VK_XFB_SEQUENCE_NATIVE VN_DEBUG
        geom="$probe_dir/xfb-sequence.geom.spv"
        case "$backend" in
            venus)
                export VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=xfb_streams,xfb_indirect,no_gpl,result
                ;;
            native)
                export VK_DRIVER_FILES="$probe_dir/venus-trial.json" WINETONG_VK_XFB_SEQUENCE_NATIVE=1
                geom="$probe_dir/xfb-sequence-native.geom.spv"
                ;;
            lavapipe)
                if [ ! -r "$probe_dir/lvp_icd.json" ]; then continue; fi
                export VK_DRIVER_FILES="$probe_dir/lvp_icd.json"
                ;;
        esac
        profile=default
        for scenario in merged split without-empty three-nonempty; do run_xfb_sequence; done
    done
    printf 'WINETONG_XFB_SEQUENCE_DONE\n'
    exit 0
fi

if [ -x "$probe_dir/venus-xfb-replay" ]; then
    replay_failed=0
    unset WINETONG_VK_XFB_REPLAY_SCATTER WINETONG_VK_XFB_REPLAY_LOWER
    replay_stream0="$probe_dir/xfb-replay-0.geom.spv"
    replay_stream1="$probe_dir/xfb-replay-1.geom.spv"
    if [ -r "$probe_dir/xfb-replay-scatter.comp.spv" ]; then
        export WINETONG_VK_XFB_REPLAY_SCATTER="$probe_dir/xfb-replay-scatter.comp.spv"
        if [ -r "$probe_dir/xfb-replay-source.geom.spv" ]; then
            export WINETONG_VK_XFB_REPLAY_LOWER=1
            replay_stream0="$probe_dir/xfb-replay-source.geom.spv"
            replay_stream1="$replay_stream0"
        fi
    fi
    for driver in /usr/local/libexec/winetong-venus.json "$probe_dir/lvp_icd.json"; do
        if [ "$driver" = "$probe_dir/lvp_icd.json" ] && [ ! -r "$driver" ]; then continue; fi
        for limited in 0 1; do
            unset WINETONG_VK_XFB_LIMITED
            if [ "$limited" = 1 ]; then export WINETONG_VK_XFB_LIMITED=1; fi
            for raster in 0 1; do
                set -- "$probe_dir/xfb-replay.vert.spv" "$replay_stream0" indirect-replay \
                    "$replay_stream1" "$probe_dir/xfb-replay-args.comp.spv"
                if [ "$raster" = 1 ]; then set -- "$@" "$probe_dir/xfb-replay.frag.spv"; fi
                status=0
                VK_DRIVER_FILES="$driver" timeout 45 "$probe_dir/venus-xfb-replay" "$@" || status=$?
                printf 'WINETONG_XFB_REPLAY_EXIT icd=%s limited=%d raster=%d status=%d\n' \
                    "${driver##*/}" "$limited" "$raster" "$status"
                if [ "$status" -ne 0 ]; then replay_failed=1; fi
            done
        done
    done
    printf 'WINETONG_XFB_REPLAY_DONE status=%d\n' "$replay_failed"
    exit "$replay_failed"
fi

if [ -x "$probe_dir/venus-queues" ]; then
    queues_failed=0
    for driver in /usr/local/libexec/winetong-venus.json "$probe_dir/lvp_icd.json"; do
        if [ "$driver" = "$probe_dir/lvp_icd.json" ] && [ ! -r "$driver" ]; then continue; fi
        status=0
        VK_DRIVER_FILES="$driver" timeout 45 "$probe_dir/venus-queues" || status=$?
        printf 'WINETONG_VENUS_QUEUES_EXIT icd=%s status=%d\n' "${driver##*/}" "$status"
        if [ "$status" -ne 0 ]; then queues_failed=1; fi
    done
    printf 'WINETONG_VENUS_QUEUES_DONE status=%d\n' "$queues_failed"
    exit "$queues_failed"
fi

if [ -x "$probe_dir/venus-multistream" ]; then
    for input in points triangles; do
        if [ "$input" = triangles ] && [ ! -r "$probe_dir/xfb-multistream-triangles.geom.spv" ]; then continue; fi
        for limited in 0 1; do
            if [ -r "$probe_dir/venus-trial.json" ]; then
                run_multistream "$probe_dir/venus-trial.json" driver "$limited" "$input"
                if [ -r "$probe_dir/xfb-attachments" ]; then
                    run_multistream "$probe_dir/venus-trial.json" driver "$limited" "$input" 1
                fi
            fi
            run_multistream /usr/local/libexec/winetong-venus.json tagged "$limited" "$input"
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                run_multistream "$probe_dir/lvp_icd.json" native "$limited" "$input"
                run_multistream "$probe_dir/lvp_icd.json" tagged "$limited" "$input"
                if [ -r "$probe_dir/xfb-attachments" ]; then
                    run_multistream "$probe_dir/lvp_icd.json" native "$limited" "$input" 1
                fi
            fi
        done
    done
    printf 'WINETONG_XFB_MULTISTREAM_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/xfb-position" ]; then
    if [ -x "$probe_dir/venus-stream-shaders" ] && [ -r "$probe_dir/geometry-linked.spv" ]; then
        for rendering in render-pass dynamic; do
            for query in outside begin-inside end-inside inside; do
                run_xfb_timing "$rendering" "$query" native regular
                run_xfb_timing "$rendering" "$query" ordered regular
            done
        done
        for capture in overflow resume; do
            run_xfb_timing dynamic inside ordered "$capture"
        done
    fi
    for bits in 64 32; do
        run_d3d11_control "$bits" 11 venus
        run_d3d11_control "$bits" 11-unlinked venus
        run_d3d11_control "$bits" 11-unordered venus
        run_d3d11_control "$bits" 11-direct venus
        run_d3d11_control "$bits" 10 venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11 lavapipe; fi
    done
    printf 'WINETONG_D3D10_TRIAL_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/d3d11-multistream-raster" ]; then
    if [ -x "$probe_dir/venus-features" ]; then
        timeout 15 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" \
            VN_DEBUG=d3d9_trial,bcn_decode,blend_pipeline,no_gpl,xfb_streams \
            "$probe_dir/venus-features" --dxvk31 || :
    fi
    for bits in 64 32; do
        run_d3d11_control "$bits" 11-multistream-raster venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11-multistream-raster lavapipe; fi
    done
    printf 'WINETONG_D3D11_MULTISTREAM_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/d3d11-indirect" ]; then
    for bits in 64 32; do
        run_d3d11_control "$bits" 11-indirect venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11-indirect lavapipe; fi
    done
    printf 'WINETONG_D3D11_INDIRECT_DONE\n'
    exit 0
fi

if [ -x "$probe_dir/venus-vertex-uav" ]; then
    status=0
    timeout 30 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json "$probe_dir/venus-vertex-uav" replay \
        "$probe_dir/vertex-uav-replay.vert.spv" "$probe_dir/vertex-uav.frag.spv" \
        "$probe_dir/vertex-uav.comp.spv" || status=$?
    printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=replay driver=venus status=%s\n' "$status"
    if [ -r "$probe_dir/vertex-input.vert.spv" ]; then
        status=0
        timeout 30 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json "$probe_dir/venus-vertex-uav" input-replay \
            "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" || status=$?
        printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=input-replay driver=venus status=%s\n' "$status"
        if [ -r "$probe_dir/vertex-replay" ]; then
            status=0
            timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=vertex_replay,result \
                "$probe_dir/venus-vertex-uav" input-driver \
                "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" || status=$?
            printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=input-driver driver=venus status=%s\n' "$status"
        fi
        if [ -r "$probe_dir/lvp_icd.json" ]; then
            for mode in input-native input-replay; do
                status=0
                timeout 30 env VK_DRIVER_FILES="$probe_dir/lvp_icd.json" "$probe_dir/venus-vertex-uav" "$mode" \
                    "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" || status=$?
                printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=%s driver=lavapipe status=%s\n' "$mode" "$status"
            done
        fi
        if [ -r "$probe_dir/d3d11-present-indexed" ]; then
            status=0
            timeout 30 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json "$probe_dir/venus-vertex-uav" input-replay \
                "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" indexed || status=$?
            printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=input-replay driver=venus indexed=1 status=%s\n' "$status"
            status=0
            timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=vertex_replay,result \
                "$probe_dir/venus-vertex-uav" input-driver \
                "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" indexed || status=$?
            printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=input-driver driver=venus indexed=1 status=%s\n' "$status"
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                status=0
                timeout 30 env VK_DRIVER_FILES="$probe_dir/lvp_icd.json" "$probe_dir/venus-vertex-uav" input-native \
                    "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" indexed || status=$?
                printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=input-native driver=lavapipe indexed=1 status=%s\n' "$status"
            fi
        fi
        if [ -r "$probe_dir/d3d11-present-restart" ] || [ -r "$probe_dir/d3d11-present-indirect-restart" ]; then
            for restart_variant in restart indirect-restart; do
                if [ "$restart_variant" = indirect-restart ] && [ ! -r "$probe_dir/d3d11-present-indirect-restart" ]; then
                    continue
                fi
                status=0
                timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=vertex_replay,result \
                    "$probe_dir/venus-vertex-uav" input-driver \
                    "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" "$restart_variant" || status=$?
                printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=input-driver driver=venus restart=1 status=%s variant=%s\n' \
                    "$status" "$restart_variant"
                if [ -r "$probe_dir/lvp_icd.json" ]; then
                    status=0
                    timeout 30 env VK_DRIVER_FILES="$probe_dir/lvp_icd.json" "$probe_dir/venus-vertex-uav" input-native \
                        "$probe_dir/vertex-input.vert.spv" "$probe_dir/vertex-uav.frag.spv" "$restart_variant" || status=$?
                    printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=input-native driver=lavapipe restart=1 status=%s variant=%s\n' \
                        "$status" "$restart_variant"
                fi
            done
        fi
    fi
    if [ -r "$probe_dir/dxvk-uav.vert.spv" ]; then
        status=0
        timeout 30 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json "$probe_dir/venus-vertex-uav" dxvk-replay \
            "$probe_dir/dxvk-uav.vert.spv" "$probe_dir/dxvk-uav.frag.spv" || status=$?
        printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=dxvk-replay driver=venus status=%s\n' "$status"
        if [ -r "$probe_dir/vertex-replay" ]; then
            status=0
            timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=vertex_replay,result \
                "$probe_dir/venus-vertex-uav" dxvk-driver \
                "$probe_dir/dxvk-uav.vert.spv" "$probe_dir/dxvk-uav.frag.spv" || status=$?
            printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=dxvk-driver driver=venus status=%s\n' "$status"
        fi
    fi
    if [ -r "$probe_dir/lvp_icd.json" ]; then
        status=0
        timeout 30 env VK_DRIVER_FILES="$probe_dir/lvp_icd.json" "$probe_dir/venus-vertex-uav" native \
            "$probe_dir/vertex-uav-native.vert.spv" "$probe_dir/vertex-uav.frag.spv" || status=$?
        printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=native driver=lavapipe status=%s\n' "$status"
        if [ -r "$probe_dir/dxvk-uav.vert.spv" ]; then
            status=0
            timeout 30 env VK_DRIVER_FILES="$probe_dir/lvp_icd.json" "$probe_dir/venus-vertex-uav" dxvk-native \
                "$probe_dir/dxvk-uav.vert.spv" "$probe_dir/dxvk-uav.frag.spv" || status=$?
            printf 'WINETONG_VK_VERTEX_UAV_EXIT mode=dxvk-native driver=lavapipe status=%s\n' "$status"
        fi
    fi
    printf 'WINETONG_VK_VERTEX_UAV_DONE\n'
    if [ ! -r "$probe_dir/d3d11-level-11-1" ]; then exit 0; fi
fi

if [ -x "$probe_dir/venus-tile-logic" ]; then
    status=0
    timeout 60 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" "$probe_dir/venus-tile-logic" tile \
        "$probe_dir/tile-logic.vert.spv" "$probe_dir/tile-uint.frag.spv" "$probe_dir/tile-unorm.frag.spv" || status=$?
    printf 'WINETONG_VK_TILE_LOGIC_EXIT mode=tile status=%s\n' "$status"
    if [ -r "$probe_dir/logic-op-tile" ]; then
        status=0
        timeout 60 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=logic_op_tile,result \
            "$probe_dir/venus-tile-logic" driver "$probe_dir/tile-logic.vert.spv" \
            "$probe_dir/native-uint.frag.spv" "$probe_dir/native-unorm.frag.spv" || status=$?
        printf 'WINETONG_VK_TILE_LOGIC_EXIT mode=driver status=%s\n' "$status"
    fi
    if [ -r "$probe_dir/lvp_icd.json" ]; then
        status=0
        timeout 60 env VK_DRIVER_FILES="$probe_dir/lvp_icd.json" "$probe_dir/venus-tile-logic" native \
            "$probe_dir/tile-logic.vert.spv" "$probe_dir/native-uint.frag.spv" "$probe_dir/native-unorm.frag.spv" || status=$?
        printf 'WINETONG_VK_TILE_LOGIC_EXIT mode=native status=%s\n' "$status"
    fi
    printf 'WINETONG_VK_TILE_LOGIC_DONE\n'
    if [ ! -r "$probe_dir/d3d11-level-11-1" ]; then exit 0; fi
fi

if [ -r "$probe_dir/d3d11-level-11-1" ]; then
    for bits in 64 32; do
        if [ -r "$probe_dir/logic-op-tile" ]; then run_d3d11_control "$bits" 11-logic venus; fi
        run_d3d11_control "$bits" 11.1 venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11.1 lavapipe; fi
    done
    if [ -r "$probe_dir/d3d11-present-11-1" ]; then
        if [ -r "$probe_dir/venus-baseline.json" ]; then
            run_d3d11_control 64 11.1-present venus-baseline vsync
            run_d3d11_control 64 11.1-present venus vsync
            run_d3d11_control 64 11.1-present venus immediate
            run_d3d11_control 64 11.1-present venus-baseline immediate
        else
            run_d3d11_control 64 11.1-present venus
        fi
    fi
    printf 'WINETONG_D3D11_LEVEL_11_1_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/d3d11-viewport" ]; then
    for bits in 64 32; do
        run_d3d11_control "$bits" 11-viewport venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11-viewport lavapipe; fi
    done
    printf 'WINETONG_D3D11_VIEWPORT_DONE\n'
    if [ ! -x "$probe_dir/venus-viewport-remap" ]; then exit 0; fi
fi

if [ -r "$probe_dir/d3d11-present" ]; then
    if [ -r "$probe_dir/d3d11-present-statistics-bench" ]; then
        failures=0
        for bits in 32 64; do
            for round in 1 2 3; do
                if [ "$round" = 2 ]; then
                    set -- venus:query venus:plain venus-baseline:plain
                else
                    set -- venus-baseline:plain venus:plain venus:query
                fi
                for item do
                    run_d3d11_control "$bits" 11-present "${item%:*}" vsync "${item#*:}" "$round" ||
                        failures=$((failures + 1))
                done
            done
        done
        printf 'WINETONG_D3D11_PRESENT_DONE failures=%d\n' "$failures"
        exit "$((failures != 0))"
    fi
    run_d3d11_control 64 11-present venus
    printf 'WINETONG_D3D11_PRESENT_DONE\n'
    exit 0
fi

if [ -x "$probe_dir/venus-tessellation-domain" ]; then
    failed=0
    for driver in venus lavapipe; do
        case "$driver" in
            venus) icd="$probe_dir/venus-trial.json" ;;
            lavapipe) icd="$probe_dir/lvp_icd.json" ;;
        esac
        [ -r "$icd" ] || continue
        for mode in full limited; do
            status=0
            (
                cd "$probe_dir"
                export VK_DRIVER_FILES="$icd"
                set -- tessellation-domain.spv tessellation-domain-reference.bin
                if [ "$mode" = limited ]; then set -- "$@" --limited; fi
                timeout 60 ./venus-tessellation-domain "$@"
            ) || status=$?
            printf 'WINETONG_TESS_DOMAIN_EXIT driver=%s mode=%s status=%d\n' "$driver" "$mode" "$status"
            if [ "$status" -ne 0 ]; then failed=1; fi
        done
    done
    printf 'WINETONG_TESS_DOMAIN_DONE status=%d\n' "$failed"
    exit "$failed"
fi

ordered_queue_failures=0
if [ -x "$probe_dir/venus-isoline-execution" ]; then
    ordered_only=0
    failures=0
    if [ -r "$probe_dir/ordered-queue" ] && [ ! -r "$probe_dir/counted-focus" ]; then ordered_only=1; fi
    for driver in venus lavapipe; do
        case "$driver" in
            venus) icd="$probe_dir/venus-trial.json" ;;
            lavapipe) icd="$probe_dir/lvp_icd.json" ;;
        esac
        [ -r "$icd" ] || continue
        modes="isoline batches queued-batches queued-batches-msaa driver-queued-batches driver-queued-batches-msaa"
        modes="$modes recorded-queued-batches recorded-queued-batches-msaa runtime-batches runtime-batches-msaa"
        if [ -r "$probe_dir/dxvk.instance.vert.spv" ]; then modes="$modes logical-tess-batches"; fi
        if [ -r "$probe_dir/tess-resources/dxvk.tesc.spv" ]; then modes="$modes isoline-resources"; fi
        if [ "$driver" = venus ]; then modes="$modes batches-large"; fi
        if [ -r "$probe_dir/triangle/triangle-domain.bin" ]; then modes="triangle-256"; fi
        if [ -r "$probe_dir/tessellation-query-lifecycle" ]; then
            modes="$modes triangle-query-lifecycle triangle-query-multi-cut"
            if [ -r "$probe_dir/triangle/dxvk.tese.xfb.spv" ]; then
                modes="$modes triangle-query-xfb triangle-query-multi-indirect"
            fi
        fi
        if [ -r "$probe_dir/tessellation-input.comp.spv" ]; then modes="$modes tessellation-input"; fi
        if [ "$ordered_only" -eq 1 ]; then
            modes="recorded-queued-batches recorded-queued-batches-msaa recorded-legacy-batches recorded-legacy-batches-msaa"
            modes="$modes recorded-group-batches recorded-group-batches-msaa"
            modes="$modes recorded-legacy-group-batches recorded-legacy-group-batches-msaa"
            modes="$modes recorded-shared-batch recorded-shared-batch-msaa"
            modes="$modes recorded-legacy-shared-batch recorded-legacy-shared-batch-msaa"
        fi
        if [ -r "$probe_dir/tessellation-counted-draws" ] || [ -r "$probe_dir/tessellation-counted-occlusion" ] ||
           [ -r "$probe_dir/ordinary-counted-occlusion" ]; then
            if [ "$ordered_only" -eq 0 ]; then modes=; fi
            if [ -r "$probe_dir/tessellation-counted-draws" ]; then modes="$modes triangle-query-counted-batches"; fi
            if [ -r "$probe_dir/tessellation-counted-occlusion" ]; then modes="$modes triangle-query-counted-occlusion"; fi
            if [ -r "$probe_dir/ordinary-counted-occlusion" ]; then modes="$modes ordinary-query-counted-occlusion"; fi
        fi
        for mode in $modes; do
            status=0
            (
                cd "$probe_dir"
                export VK_DRIVER_FILES="$icd"
                case "$mode" in
                    triangle-query-counted-batches|triangle-query-counted-occlusion)
                        cd triangle
                        if [ "$driver" = venus ]; then
                            export VN_DEBUG=compute_statistics,ordered_submit,ordered_record,ordered_batch,tess_execution,ordered_count
                            export MESA_LOG_LEVEL=debug
                            trace=$(mktemp /tmp/winetong-tessellation-counted.XXXXXX) || exit "$?"
                            trap 'rm -f -- "$trace"' EXIT
                            result=0
                            timeout 100 ../venus-isoline-execution "--$mode" --venus >"$trace" 2>&1 || result=$?
                            if [ -r "$probe_dir/counted-focus" ]; then
                                grep -E '^VENUS_(ISOLINE_EXECUTION|TESS_COUNT)|WINETONG_VENUS_QUEUE runtime-count|WINETONG_VENUS_TESSELLATION native-fallback' "$trace" || :
                            else
                                cat "$trace"
                            fi
                            [ "$result" -eq 0 ] || exit "$result"
                            for indexed in 0 1; do
                                if [ "$mode" = triangle-query-counted-occlusion ]; then
                                    grep -Fq "runtime-count indexed=$indexed count=0 max=130 captured_batches=0" "$trace" || exit "$?"
                                fi
                                grep -Fq "runtime-count indexed=$indexed count=129 max=130 captured_batches=3" "$trace" || exit "$?"
                                grep -Fq "runtime-count indexed=$indexed count=130 max=130 captured_batches=3" "$trace" || exit "$?"
                            done
                            test "$(grep -Fc 'WINETONG_VENUS_TESSELLATION native-fallback' "$trace")" -eq 2
                        else
                            timeout 40 ../venus-isoline-execution "--$mode"
                        fi
                        ;;
                    ordinary-query-counted-occlusion)
                        cd triangle
                        if [ "$driver" = venus ]; then
                            export VN_DEBUG=compute_statistics,vertex_replay,geometry_output,clipping_input,clipping_output,ordered_submit,ordered_record,ordered_batch,tess_execution,ordered_count
                            export MESA_LOG_LEVEL=debug
                            trace=$(mktemp /tmp/winetong-ordinary-counted-occlusion.XXXXXX) || exit "$?"
                            trap 'rm -f -- "$trace"' EXIT
                            result=0
                            timeout 100 ../venus-isoline-execution "--$mode" --venus >"$trace" 2>&1 || result=$?
                            cat "$trace"
                            [ "$result" -eq 0 ] || exit "$result"
                            for indexed in 0 1; do
                                grep -Fq "ordinary-count indexed=$indexed count=0 max=130 executed=0 available=1" "$trace" || exit "$?"
                                grep -Fq "ordinary-count indexed=$indexed count=129 max=130 executed=3 available=1" "$trace" || exit "$?"
                                grep -Fq "ordinary-count indexed=$indexed count=130 max=130 executed=4 available=1" "$trace" || exit "$?"
                                grep -Fq "ordinary-count indexed=$indexed count=130 max=130 executed=4 available=0" "$trace" || exit "$?"
                            done
                        else
                            timeout 45 ../venus-isoline-execution "--$mode"
                        fi
                        ;;
                    tessellation-input)
                        timeout 30 ./venus-isoline-execution --tessellation-input tessellation-input.comp.spv
                        ;;
                    triangle-256)
                        cd triangle
                        if [ "$driver" = venus ] && [ -r "$probe_dir/tessellation-driver" ]; then
                            export VN_DEBUG=ordered_submit,ordered_record,ordered_batch,tess_execution MESA_LOG_LEVEL=debug
                            trace=$(mktemp /tmp/winetong-tessellation-driver.XXXXXX) || exit "$?"
                            trap 'rm -f -- "$trace"' EXIT
                            result=0
                            timeout 40 ../venus-isoline-execution --triangle-256 >"$trace" 2>&1 || result=$?
                            cat "$trace"
                            [ "$result" -eq 0 ] || exit "$result"
                            grep -Fq 'WINETONG_VENUS_TESSELLATION instances=256 batches=32 control=512 evaluation=4864' "$trace"
                        else
                            timeout 40 ../venus-isoline-execution --triangle-256
                        fi
                        ;;
                    triangle-query-lifecycle|triangle-query-xfb|triangle-query-multi-cut|triangle-query-multi-indirect)
                        cd triangle
                        if [ "$driver" = venus ]; then
                            export VN_DEBUG=compute_statistics,ordered_submit,ordered_record,ordered_batch,tess_execution
                            case "$mode" in
                                triangle-query-xfb|triangle-query-multi-indirect) export VN_DEBUG="$VN_DEBUG,xfb_streams" ;;
                            esac
                            export MESA_LOG_LEVEL=debug
                        fi
                        trace=$(mktemp /tmp/winetong-tessellation-query.XXXXXX) || exit "$?"
                        trap 'rm -f -- "$trace"' EXIT
                        failed=0
                        for wait_flag in wait no-wait; do
                            set -- "--$mode"
                            if [ "$wait_flag" = no-wait ]; then set -- "$@" --no-wait; fi
                            result=0
                            timeout 40 ../venus-isoline-execution "$@" >"$trace" 2>&1 || result=$?
                            cat "$trace"
                            if [ "$result" -eq 0 ] && [ "$driver" = venus ]; then
                                grep -Fq 'WINETONG_VENUS_TESSELLATION instances=17 batches=3 control=34 evaluation=323' "$trace" &&
                                    grep -Fq 'VENUS_QUERY_LIFECYCLE PASS pending_host_poll=1' "$trace" || result=$?
                                if [ "$result" -eq 0 ] && [ "$mode" = triangle-query-multi-cut ]; then
                                    grep -Fq 'WINETONG_VENUS_TESSELLATION instances=3 batches=1 control=6 evaluation=57' "$trace" || result=$?
                                fi
                                if [ "$result" -eq 0 ] && [ "$mode" = triangle-query-multi-indirect ]; then
                                    grep -Fq 'WINETONG_VENUS_TESSELLATION instances=3 batches=2 control=6 evaluation=57' "$trace" || result=$?
                                fi
                            fi
                            printf 'WINETONG_TESS_QUERY_EXIT mode=%s driver=%s wait=%s status=%d\n' \
                                "$mode" "$driver" "$wait_flag" "$result"
                            if [ "$failed" -eq 0 ]; then failed=$result; fi
                        done
                        exit "$failed"
                        ;;
                    isoline)
                        timeout 30 ./venus-isoline-execution dxvk.vert.spv dxvk.tesc.spv dxvk.tese.spv dxvk.frag.spv \
                            tesc.comp.spv tese.comp.spv replay.vert.spv ;;
                    isoline-resources)
                        for shift in 0 2; do
                            timeout 30 ./venus-isoline-execution dxvk.vert.spv tess-resources/dxvk.tesc.spv \
                                tess-resources/dxvk.tese.spv dxvk.frag.spv tess-resources/tesc.comp.spv \
                                tess-resources/tese.comp.spv replay.vert.spv --resources "$shift" || exit "$?"
                        done ;;
                    batches|batches-large|queued-batches|queued-batches-msaa)
                        timeout 30 ./venus-isoline-execution "--$mode" batches.comp.spv replay.vert.spv dxvk.frag.spv ;;
                    driver-queued-batches|driver-queued-batches-msaa)
                        VN_DEBUG=ordered_submit MESA_LOG_LEVEL=debug timeout 30 ./venus-isoline-execution \
                            "--$mode" batches.comp.spv replay.vert.spv dxvk.frag.spv ;;
                    recorded-queued-batches*|recorded-legacy-batches*|recorded-group-batches*|recorded-legacy-group-batches*|recorded-shared-batch*|recorded-legacy-shared-batch*)
                        trace=$(mktemp /tmp/winetong-recorded-batches.XXXXXX) || exit "$?"
                        trap 'rm -f -- "$trace"' EXIT
                        result=0
                        VN_DEBUG=ordered_submit,ordered_record MESA_LOG_LEVEL=debug timeout 30 ./venus-isoline-execution \
                            "--$mode" batches.comp.spv replay.vert.spv dxvk.frag.spv >"$trace" 2>&1 || result=$?
                        if [ "$ordered_only" -eq 1 ] && [ "$driver" = venus ]; then
                            expected_splits=6
                            expected_indices='10 10 10 4 10 8 '
                            expected_groups=0
                            group_pattern=
                            case "$mode" in
                                recorded-legacy-*) submit_api=legacy ;;
                                *) submit_api=submit2 ;;
                            esac
                            case "$mode" in
                                *-group-batches*)
                                    group_pattern="submit-group batches=2 api=$submit_api"
                                    expected_groups=2 ;;
                                *-shared-batch*)
                                    group_pattern="submit-shared-batch batches=1 jobs=2 api=$submit_api"
                                    expected_groups=2
                                    expected_splits=8
                                    expected_indices='10 10 10 4 10 10 8 10 ' ;;
                            esac
                            groups=0
                            if [ -n "$group_pattern" ]; then
                                groups=$(grep -Fc "WINETONG_VENUS_QUEUE $group_pattern" "$trace" || :)
                            fi
                            indices=$(sed -n 's/.*WINETONG_VENUS_QUEUE indexed-indirect-args indices=\([0-9][0-9]*\) instances=1 .*/\1/p' "$trace" | tr '\n' ' ')
                            recorded=$(grep -Fc 'WINETONG_VENUS_QUEUE record-indexed-indirect' "$trace" || :)
                            prefixes=$(grep -Fc 'WINETONG_VENUS_QUEUE split-prefix' "$trace" || :)
                            suffixes=$(grep -Fc 'WINETONG_VENUS_QUEUE split-suffix' "$trace" || :)
                            probe_status=$result
                            if [ "$result" -eq 0 ] && { [ "$indices" != "$expected_indices" ] ||
                                [ "$groups" -ne "$expected_groups" ] || [ "$recorded" -ne "$expected_splits" ] ||
                                [ "$prefixes" -ne "$expected_splits" ] || [ "$suffixes" -ne "$expected_splits" ]; }; then
                                result=1
                            fi
                            printf 'WINETONG_VK_ORDERED_TRACE mode=%s probe=%s status=%s groups=%s recorded=%s prefixes=%s suffixes=%s indices="%s"\n' \
                                "$mode" "$probe_status" "$result" "$groups" "$recorded" "$prefixes" "$suffixes" "$indices"
                        fi
                        if [ "$result" -ne 0 ] || [ "$ordered_only" -eq 0 ]; then
                            cat "$trace"
                        else
                            sed -n '/^VENUS_ISOLINE_EXECUTION device=/p; /^VENUS_ORDERED_BATCHES /p' "$trace"
                        fi
                        exit "$result" ;;
                    runtime-batches|runtime-batches-msaa)
                        VN_DEBUG=ordered_submit,ordered_record,ordered_batch MESA_LOG_LEVEL=debug timeout 30 ./venus-isoline-execution \
                            "--$mode" batches.comp.spv instances.vert.spv dxvk.frag.spv ;;
                    logical-tess-batches)
                        trace=$(mktemp /tmp/winetong-logical-tess.XXXXXX) || exit "$?"
                        if VN_DEBUG=ordered_submit,ordered_record,ordered_batch MESA_LOG_LEVEL=debug timeout 30 ./venus-isoline-execution \
                            "--$mode" batches.comp.spv dxvk.instance.vert.spv dxvk.frag.spv dxvk.tesc.spv dxvk.tese.spv >"$trace" 2>&1; then
                            if [ "$driver" = venus ]; then
                                if [ "$(grep -Fc 'WINETONG_VENUS_QUEUE logical-base-instance' "$trace")" != 5 ]; then
                                    cat "$trace"; exit 1
                                fi
                                for pair in 0:0 1:1 5:1 6:2 17:4; do
                                    if ! grep -Fq "runtime-batches instances=${pair%:*} first_instance=11 batches=${pair#*:}" "$trace"; then
                                        cat "$trace"; exit 1
                                    fi
                                done
                                printf 'WINETONG_LOGICAL_TESS driver=venus adjusted_draws=5 batches=0,1,1,2,4 result=pass\n'
                            fi
                            grep '^VENUS_RUNTIME_BATCHES ' "$trace"
                            rm -f -- "$trace"
                        else
                            result=$?
                            cat "$trace"; exit "$result"
                        fi ;;
                esac
            ) || status=$?
            printf 'WINETONG_TESS_POC_EXIT mode=%s driver=%s status=%d\n' "$mode" "$driver" "$status"
            if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
        done
    done
    if [ "$ordered_only" -eq 1 ] || [ -r "$probe_dir/tessellation-counted-draws" ] || [ -r "$probe_dir/counted-focus" ]; then
        printf 'WINETONG_VK_ORDERED_QUEUE_DONE failures=%d\n' "$failures"
        if [ ! -r "$probe_dir/d3d-msaa-query" ] && [ ! -r "$probe_dir/counted-focus" ]; then exit "$((failures != 0))"; fi
        ordered_queue_failures=$failures
    else
        printf 'WINETONG_TESS_POC_DONE\n'
        if [ ! -r "$probe_dir/d3d11-tessellation" ]; then exit 0; fi
    fi
fi

run_ia_statistics() (
    failures=0
    modes='direct indirect restart16 restart32 fragment fragment-legacy'
    if [ -r "$probe_dir/ia-stats.geom.spv" ]; then
        modes="$modes geometry-direct geometry-indirect geometry-restart32 geometry-fragment-direct
geometry-fragment-raw geometry-fragment-raw-compact geometry-fragment-compact geometry-fragment geometry-fragment-submit2"
        modes="$modes geometry-fragment-raw-split geometry-fragment-split
geometry-fragment-tagged geometry-fragment-tagged-fixed geometry-fragment-tagged-single"
        if [ -r "$probe_dir/lvp_icd.json" ]; then modes="$modes geometry-fragment-software geometry-fragment-tagged-software"; fi
    fi
    if [ -f "$probe_dir/ia-individual-draws" ]; then
        modes='geometry-fragment-tagged-mask geometry-fragment-tagged-mask-fixed geometry-fragment-tagged-mask-statistics'
    fi
    if [ -f "$probe_dir/ia-stats-output.geom.spv" ]; then
        modes="$modes geometry-fragment-output-statistics geometry-fragment-output-statistics-legacy"
    fi
    if [ -f "$probe_dir/ia-stats-clipping.geom.spv" ]; then
        modes="$modes geometry-fragment-clipping-input vertex-clipping-input-discard vertex-clipping-input-restart"
    fi
    if [ -r "$probe_dir/clipping-statistics.comp.spv" ]; then
        modes="$modes geometry-fragment-clipping-output"
    fi
    if [ -f "$probe_dir/ia-ordinary-statistics" ]; then
        modes='ordinary-vs ordinary-vs-indirect ordinary-vs-byte-count-capability ordinary-vs-multidraw'
        if [ -r "$probe_dir/lvp_icd.json" ]; then
            modes="$modes ordinary-vs-software ordinary-vs-indirect-software ordinary-vs-byte-count-software ordinary-vs-multidraw-software"
        fi
        if [ -r "$probe_dir/ia-stats-output.geom.spv" ]; then
            modes="$modes ordinary-vs-geometry ordinary-vs-indirect-geometry"
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                modes="$modes ordinary-vs-geometry-software ordinary-vs-indirect-geometry-software"
            fi
        fi
    fi
    if [ -f "$probe_dir/ia-counted-statistics" ]; then
        modes=
        for count in 0 1 2 3 5; do
            modes="$modes ordinary-vs-indirect-count-$count"
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                modes="$modes ordinary-vs-indirect-count-$count-software"
            fi
        done
    fi
    if [ -f "$probe_dir/ia-counted-large-statistics" ]; then
        if [ ! -f "$probe_dir/ia-counted-statistics" ]; then modes=; fi
        for count in 0 129 137; do
            modes="$modes ordinary-vs-large-indirect-count-$count"
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                modes="$modes ordinary-vs-large-indirect-count-$count-software"
            fi
        done
    fi
    if [ -r "$probe_dir/ia-counted-draw-index" ]; then
        modes="$modes ordinary-vs-draw-index-0 ordinary-vs-draw-index-129 ordinary-vs-draw-index-overflow"
        if [ -r "$probe_dir/lvp_icd.json" ]; then
            modes="$modes ordinary-vs-draw-index-0-software ordinary-vs-draw-index-129-software ordinary-vs-draw-index-overflow-software"
        fi
    fi
    if [ -r "$probe_dir/ia-counted-instance-batches" ]; then
        if [ -r "$probe_dir/counted-focus" ]; then modes=; fi
        modes="$modes ordinary-vs-instance-batches"
        if [ -r "$probe_dir/lvp_icd.json" ]; then modes="$modes ordinary-vs-instance-batches-software"; fi
    fi
    if [ -r "$probe_dir/ia-counted-instance-inputs" ]; then
        modes="$modes ordinary-vs-instance-inputs"
        if [ -r "$probe_dir/lvp_icd.json" ]; then modes="$modes ordinary-vs-instance-inputs-software"; fi
    fi
    for mode in $modes; do
        status=0
        shader=ia-stats.frag.spv
        vertex=ia-stats.vert.spv
        geometry=
        profile=$mode
        driver="$probe_dir/venus-trial.json"
        run_profile=trial
        debug=compute_statistics,result
        submit2=0
        split_rendering=0
        tagged=0
        fixed_counts=0
        geometry_output=0
        clipping_input=0
        clipping_output=0
        discard_draw=0
        gpu_draw_count=
        draw_index=
        instance_attributes=0
        case "$mode" in
            ordinary-vs*)
                vertex=ia-stats-ordinary.vert.spv
                submit2=1
                run_profile=native
                profile=${mode%-software}
                case "$profile" in
                    ordinary-vs-instance-batches|ordinary-vs-instance-inputs)
                        gpu_draw_count=129
                        draw_index=instance-batches
                        vertex=ia-stats-instance-batches.vert.spv
                        shader=ia-stats-instance-batches.frag.spv
                        if [ "$profile" = ordinary-vs-instance-inputs ]; then
                            instance_attributes=1
                            vertex=ia-stats-instance-inputs.vert.spv
                        fi
                        profile=ordinary-vs-large-indirect-count
                        ;;
                    ordinary-vs-draw-index-*)
                        gpu_draw_count=${profile##*-}
                        draw_index=1
                        if [ "$gpu_draw_count" = overflow ]; then
                            gpu_draw_count=129
                            case "$mode" in
                                *-software) draw_index=overflow-reference ;;
                                *) draw_index=overflow ;;
                            esac
                        fi
                        profile=ordinary-vs-large-indirect-count
                        vertex=ia-stats-draw-index.vert.spv
                        shader=ia-stats-draw-index.frag.spv
                        ;;
                    ordinary-vs-large-indirect-count-*)
                        gpu_draw_count=${profile##*-}
                        profile=ordinary-vs-large-indirect-count
                        shader=ia-stats-fragment.frag.spv
                        ;;
                    ordinary-vs-indirect-count-*)
                        gpu_draw_count=${profile##*-}
                        profile=ordinary-vs-indirect-count
                        ;;
                    *-geometry)
                        geometry="$probe_dir/ia-stats-output.geom.spv"
                        profile=${profile%-geometry}
                        ;;
                esac
                case "$mode" in
                    *-software)
                        driver="$probe_dir/lvp_icd.json"
                        debug=
                        ;;
                    *)
                        debug=compute_statistics,vertex_replay,geometry_output,clipping_input,clipping_output,ordered_submit,ordered_record,ordered_batch,tess_execution,result
                        if [ "$profile" = ordinary-vs-large-indirect-count ]; then
                            debug="$debug,ordered_count"
                        fi
                        if [ "$draw_index" = instance-batches ]; then
                            debug="$debug,ordered_count_instances"
                        fi
                        ;;
                esac
                ;;
            fragment|fragment-legacy) shader="ia-stats-$mode.frag.spv"; profile=fragment ;;
            vertex-clipping-input-discard)
                profile=fragment-direct
                shader=ia-stats-fragment.frag.spv
                clipping_input=1
                discard_draw=1
                debug=compute_statistics,geometry_output,clipping_input,result
                ;;
            vertex-clipping-input-restart)
                profile=restart32
                clipping_input=1
                debug=compute_statistics,geometry_output,clipping_input,result
                ;;
            geometry-*)
                geometry="$probe_dir/ia-stats.geom.spv"
                profile=${mode#geometry-}
                case "$profile" in fragment*) shader=ia-stats-geometry.frag.spv ;; esac
                case "$profile" in
                    fragment-raw|fragment-raw-compact) debug= ;;
                    fragment-direct|fragment-compact) submit2=1 ;;
                    fragment-submit2) profile=fragment; submit2=1 ;;
                    fragment-raw-split) profile=fragment-raw; split_rendering=1; debug= ;;
                    fragment-split) profile=fragment; submit2=1; split_rendering=1 ;;
                    fragment-tagged) profile=fragment-raw; tagged=1; debug= ;;
                    fragment-tagged-fixed) profile=fragment-raw; tagged=1; fixed_counts=1; debug= ;;
                    fragment-tagged-single) profile=fragment-raw; tagged=1; fixed_counts=single; debug= ;;
                    fragment-output-statistics|fragment-output-statistics-legacy)
                        if [ "$profile" = fragment-output-statistics ]; then submit2=1; fi
                        profile=fragment
                        geometry="$probe_dir/ia-stats-output.geom.spv"
                        geometry_output=1
                        tagged=1
                        debug=compute_statistics,indirect_draws,geometry_output,result
                        ;;
                    fragment-clipping-input|fragment-clipping-output)
                        if [ "$profile" = fragment-clipping-output ]; then clipping_output=1; fi
                        profile=fragment
                        geometry="$probe_dir/ia-stats-clipping.geom.spv"
                        geometry_output=1
                        clipping_input=1
                        tagged=1
                        submit2=1
                        debug=compute_statistics,indirect_draws,geometry_output,clipping_input,result
                        if [ "$clipping_output" = 1 ]; then debug="$debug,clipping_output"; fi
                        ;;
                    fragment-tagged-mask|fragment-tagged-mask-fixed|fragment-tagged-mask-statistics)
                        debug=compute_statistics,indirect_draws,result
                        tagged=1
                        case "$profile" in
                            fragment-tagged-mask) profile=fragment-raw ;;
                            fragment-tagged-mask-fixed) profile=fragment-raw; fixed_counts=1 ;;
                            fragment-tagged-mask-statistics) profile=fragment; submit2=1 ;;
                        esac
                        ;;
                    fragment-software|fragment-tagged-software)
                        if [ "$profile" = fragment-tagged-software ]; then tagged=1; fi
                        driver="$probe_dir/lvp_icd.json"
                        profile=fragment-raw
                        run_profile=native
                        debug=
                        ;;
                esac
                ;;
        esac
        set -- "$probe_dir/$vertex" "$probe_dir/$shader" "$probe_dir/ia-stats.comp.spv"
        if [ "$profile" != direct ]; then set -- "$@" "$profile"; fi
        log="$trial/ia-$mode.log"
        timeout 30 env VK_DRIVER_FILES="$driver" VN_DEBUG="$debug" MESA_LOG_LEVEL=debug WINETONG_IA_SUBMIT2="$submit2" \
            WINETONG_IA_SPLIT_RENDERING="$split_rendering" WINETONG_IA_GEOMETRY_SPV="$geometry" \
            WINETONG_IA_TAG_DRAWS="$tagged" WINETONG_IA_FIXED_DRAW_COUNTS="$fixed_counts" \
            WINETONG_IA_GEOMETRY_OUTPUT_QUERY="$geometry_output" \
            WINETONG_IA_CLIPPING_INPUT_QUERY="$clipping_input" WINETONG_IA_CLIPPING_OUTPUT_QUERY="$clipping_output" \
            WINETONG_IA_DISCARD_DRAW="$discard_draw" WINETONG_IA_GPU_DRAW_COUNT="$gpu_draw_count" \
            WINETONG_IA_DRAW_INDEX="$draw_index" WINETONG_IA_INSTANCE_ATTRIBUTES="$instance_attributes" \
            "$probe_dir/venus-ia-statistics" "$run_profile" "$@" > "$log" 2>&1 || status=$?
        if [ -r "$probe_dir/counted-focus" ]; then
            grep -E '^VENUS_IA_STATISTICS|WINETONG_VENUS_INSTANCE_TAIL|WINETONG_VENUS_QUEUE ordinary-(count|instance-batches)' "$log" || :
        else
            cat "$log"
        fi
        if [ -n "$gpu_draw_count" ] && [ "$driver" = "$probe_dir/venus-trial.json" ]; then
            if [ "$profile" = ordinary-vs-large-indirect-count ]; then
                actual=$gpu_draw_count
                executed=3
                if [ "$actual" -gt 130 ]; then actual=130; fi
                if [ "$actual" -eq 0 ]; then executed=0; fi
                available=1
                if [ "$draw_index" = overflow ]; then available=0; fi
                for indexed in 0 1; do
                    grep -Fq "ordinary-count indexed=$indexed count=$actual max=130 executed=$executed available=$available" "$log" ||
                        status=1
                    if [ "$draw_index" = instance-batches ]; then
                        first_instance=$((2 << indexed))
                        max_capacity=$((16384 << indexed))
                        batch_capacity=$(sed -nE "s/.*ordinary-instance-batches indexed=$indexed slot=128 instances=262144 first_instance=$first_instance batches=([2-9]|[1-9][0-9]+) max_batch=([1-9][0-9]*).*/\2/p" "$log")
                        case "$batch_capacity" in
                            ''|*[!0-9]*) status=1 ;;
                            *) if [ "$batch_capacity" -gt "$max_capacity" ]; then status=1; fi ;;
                        esac
                    fi
                done
            else
                grep -Fq 'WINETONG_VENUS_INDIRECT_COUNT_REPLAY indexed=0 slots=3' "$log" &&
                    grep -Fq 'WINETONG_VENUS_INDIRECT_COUNT_REPLAY indexed=1 slots=3' "$log" || status=1
            fi
        fi
        printf 'WINETONG_VK_IA_STATS_EXIT mode=%s status=%d\n' "$mode" "$status"
        if [ "$status" != 0 ]; then failures=$((failures + 1)); fi
    done
    printf 'WINETONG_VK_IA_STATS_DONE failures=%d\n' "$failures"
    return "$failures"
)

run_stream_records_case() (
    icd=$1 route=$2 layout=$3 shader=$4
    shift 4
    start=0
    if [ "${1:-}" = --prefix16 ]; then start=16; fi
    cd "$probe_dir/stream-records" || return 1
    trace=$(mktemp /tmp/winetong-stream-records.XXXXXX) || return 1
    trap 'unlink -- "$trace"' EXIT
    [ -r "$probe_dir/$icd.json" ] || return 1
    debug=
    if [ "$icd" = venus-trial ]; then
        debug=xfb_streams,result
        if [ "$route" = tess ]; then
            debug="$debug,compute_statistics,tess_execution,ordered_record,ordered_submit,ordered_batch"
        fi
    fi
    status=0
    timeout 40 env VK_DRIVER_FILES="$probe_dir/$icd.json" VN_DEBUG="$debug" MESA_LOG_LEVEL=debug \
        ./records --stream-triangle-records "$route" "$shader" "$@" >"$trace" 2>&1 || status=$?
    grep -E '^WINETONG_VK_STREAM_RECORD |^VENUS_ISOLINE_EXECUTION |WINETONG_VENUS_TESSELLATION (app-stream |geometry-position=|pipeline-contract=|geometry-interface|recording-ineligible|query-ineligible|invalid-)' "$trace" || :
    replay=0
    if [ "$icd" = venus-trial ] && [ "$route" = tess ]; then
        if grep -q 'WINETONG_VENUS_TESSELLATION app-stream ' "$trace"; then replay=1; else status=1; fi
    fi
    printf 'WINETONG_VK_STREAM_RECORD_EXIT icd=%s route=%s layout=%s status=%d replay=%d start=%d\n' \
        "$icd" "$route" "$layout" "$status" "$replay" "$start"
    if [ "$status" -ne 0 ]; then
        sleep 0.2
        grep '^WINETONG_VK_STREAM_RECORD_VERTEX ' "$trace" || :
    fi
    sleep 0.2
    return "$status"
)

run_stream_records() (
    failed=0
    for icd in venus-trial lvp_icd; do
        for route in native tess; do
            for layout in separate packed; do
                run_stream_records_case "$icd" "$route" "$layout" "$layout-$route.geom.spv" || failed=$((failed + 1))
            done
        done
    done
    return "$failed"
)

run_msaa_application() (
    failed=0
    for bits in 64 32; do
        for mode in 11-msaa-statistics 10.1-msaa-statistics; do
            run_d3d11_control "$bits" "$mode" venus || failed=$((failed + 1))
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                run_d3d11_control "$bits" "$mode" lavapipe || failed=$((failed + 1))
            fi
            if [ -r "$probe_dir/d3d-msaa-pixel-controls" ]; then
                for route in native-4x native-1x-inline native-1x-secondary; do
                    run_d3d11_control "$bits" "${mode%-statistics}-pixels" venus "$route" || failed=$((failed + 1))
                done
            fi
        done
    done
    printf 'WINETONG_D3D_MSAA_DONE failures=%d\n' "$failed"
    return "$failed"
)

run_msaa_secondary_statistics() (
    if [ ! -x "$probe_dir/venus-msaa-secondary-statistics" ]; then exit 0; fi
    failures=0
    for driver in venus lavapipe; do
        case "$driver" in
            venus)
                icd="$probe_dir/venus-trial.json"
                debug=compute_statistics,tess_execution,ordered_record,ordered_submit,ordered_batch
                replay_debug="$debug,vertex_replay,msaa_secondary_replay"
                full_debug="$replay_debug,geometry_output,clipping_input,clipping_output" ;;
            lavapipe)
                icd="$probe_dir/lvp_icd.json"
                debug=
                replay_debug=
                full_debug= ;;
        esac
        status=0
        timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$debug" "$probe_dir/venus-msaa-secondary-statistics" \
            "$probe_dir/venus-msaa-secondary-statistics.vert.spv" \
            "$probe_dir/venus-msaa-secondary-statistics.frag.spv" || status=$?
        printf 'WINETONG_VK_MSAA_SECONDARY_EXIT driver=%s status=%d\n' "$driver" "$status"
        if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
        if [ -f "$probe_dir/msaa-secondary-replay" ]; then
            status=0
            timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$replay_debug" \
                "$probe_dir/venus-msaa-secondary-statistics" \
                "$probe_dir/venus-msaa-secondary-statistics.vert.spv" \
                "$probe_dir/venus-msaa-secondary-statistics.frag.spv" --vertex-statistics || status=$?
            printf 'WINETONG_VK_MSAA_SECONDARY_REPLAY_EXIT driver=%s status=%d\n' "$driver" "$status"
            if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
        fi
        if [ -f "$probe_dir/msaa-secondary-full" ]; then
            for mode in vertex geometry; do
                geom=
                if [ "$mode" = geometry ]; then geom="$probe_dir/venus-msaa-secondary-full.geom.spv"; fi
                status=0
                timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$full_debug" \
                    "$probe_dir/venus-msaa-secondary-statistics" "$probe_dir/venus-msaa-secondary-full.vert.spv" \
                    "$probe_dir/venus-msaa-secondary-statistics.frag.spv" --all-statistics ${geom:+"$geom"} || status=$?
                printf 'WINETONG_VK_MSAA_SECONDARY_FULL_EXIT driver=%s mode=%s status=%d\n' "$driver" "$mode" "$status"
                if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
            done
            for mode in vertex-input vertex-input-inline vertex-input-outer-query; do
                status=0
                argument=$mode
                if [ "$driver" = lavapipe ] && [ "$mode" = vertex-input-outer-query ]; then
                    argument=$mode-reference
                fi
                timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$full_debug" \
                    "$probe_dir/venus-msaa-secondary-statistics" "$probe_dir/venus-msaa-secondary-input.vert.spv" \
                    "$probe_dir/venus-msaa-secondary-statistics.frag.spv" "--$argument" || status=$?
                printf 'WINETONG_VK_MSAA_SECONDARY_FULL_EXIT driver=%s mode=%s status=%d\n' "$driver" "$mode" "$status"
                if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
            done
            status=0
            timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$full_debug" \
                "$probe_dir/venus-msaa-secondary-statistics" "$probe_dir/venus-msaa-secondary-full.vert.spv" \
                "$probe_dir/venus-msaa-secondary-depth.frag.spv" --depth-resolve-outer-query || status=$?
            printf 'WINETONG_VK_MSAA_SECONDARY_FULL_EXIT driver=%s mode=depth-resolve-outer-query status=%d\n' \
                "$driver" "$status"
            if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
            for mode in multi-draw indexed-multi-draw shared-indexed-multi-draw; do
                status=0
                timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$full_debug" \
                    "$probe_dir/venus-msaa-secondary-statistics" "$probe_dir/venus-msaa-secondary-full.vert.spv" \
                    "$probe_dir/venus-msaa-secondary-statistics.frag.spv" "--$mode" || status=$?
                if [ "$status" -eq 77 ] && [ "$driver" = venus ]; then
                    printf 'WINETONG_VK_MSAA_SECONDARY_MULTIDRAW_UNAVAILABLE driver=%s mode=%s feature=multiDraw\n' "$driver" "$mode"
                    continue
                fi
                printf 'WINETONG_VK_MSAA_SECONDARY_MULTIDRAW_EXIT driver=%s mode=%s status=%d\n' "$driver" "$mode" "$status"
                if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
            done
        fi
        if [ -f "$probe_dir/msaa-secondary-indirect" ]; then
            for mode in indirect indexed-indirect counted-indirect counted-indexed-indirect; do
                status=0
                timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$full_debug" \
                    "$probe_dir/venus-msaa-secondary-statistics" "$probe_dir/venus-msaa-secondary-full.vert.spv" \
                    "$probe_dir/venus-msaa-secondary-statistics.frag.spv" "--$mode" \
                    "$probe_dir/venus-msaa-secondary-indirect.comp.spv" || status=$?
                printf 'WINETONG_VK_MSAA_SECONDARY_INDIRECT_EXIT driver=%s mode=%s status=%d\n' "$driver" "$mode" "$status"
                if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
            done
        fi
        if [ -f "$probe_dir/msaa-secondary-blend" ]; then
            status=0
            timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="${full_debug:+$full_debug,}blend_pipeline" \
                "$probe_dir/venus-msaa-secondary-statistics" "$probe_dir/venus-msaa-secondary-full.vert.spv" \
                "$probe_dir/venus-msaa-secondary-statistics.frag.spv" --all-statistics-blend || status=$?
            printf 'WINETONG_VK_MSAA_SECONDARY_BLEND_EXIT driver=%s status=%d\n' "$driver" "$status"
            if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
        fi
    done
    sleep 0.2
    printf 'WINETONG_VK_MSAA_SECONDARY_DONE failures=%d\n' "$failures"
    return "$failures"
)

if [ -r "$probe_dir/counted-focus" ]; then
    failures=$ordered_queue_failures
    run_ia_statistics || failures=$((failures + $?))
    printf 'WINETONG_VK_COUNTED_FOCUS_DONE failures=%d\n' "$failures"
    exit "$failures"
fi

if [ -r "$probe_dir/d3d-msaa-query" ] && [ ! -r "$probe_dir/dxvk-tessellation-compat" ]; then
    failures=$ordered_queue_failures
    if [ -r "$probe_dir/ia-counted-statistics" ] || [ -r "$probe_dir/ia-counted-large-statistics" ]; then
        run_ia_statistics || failures=$((failures + $?))
    fi
    run_msaa_secondary_statistics || failures=$((failures + $?))
    run_msaa_application || failures=$((failures + $?))
    exit "$failures"
fi

if [ -r "$probe_dir/d3d11-tessellation" ]; then
    if [ -r "$probe_dir/dxvk-tessellation-compat" ]; then
        failures=$ordered_queue_failures
        if [ -r "$probe_dir/d3d-msaa-query" ]; then
            run_msaa_application || failures=$((failures + $?))
        fi
        if [ -x "$probe_dir/stream-records/records" ]; then
            run_stream_records || failures=$((failures + $?))
        fi
        for bits in 64 32; do
            for mode in 11-tessellation-compat 10.0-statistics 10.1-statistics 11-draw-auto 11-draw-auto-statistics; do
                run_d3d11_control "$bits" "$mode" venus || failures=$((failures + 1))
                if [ -r "$probe_dir/lvp_icd.json" ]; then
                    run_d3d11_control "$bits" "$mode" lavapipe || failures=$((failures + 1))
                fi
            done
        done
        if [ -f "$probe_dir/ia-ordinary-statistics" ] && [ -x "$probe_dir/venus-ia-statistics" ]; then
            run_ia_statistics || failures=$((failures + 1))
        fi
        run_msaa_secondary_statistics || failures=$((failures + $?))
        if [ -x "$probe_dir/variable-patch/probe" ]; then
            inputs=compact
            if [ -f "$probe_dir/variable-patch/padded" ]; then inputs="$inputs padded"; fi
            if [ -f "$probe_dir/variable-patch/native" ]; then inputs="$inputs native"; fi
            if [ -f "$probe_dir/variable-patch/divisors" ]; then inputs="$inputs divisor0 divisor1 divisor2"; fi
            for driver in venus lavapipe; do
                case "$driver" in
                    venus)
                        icd="$probe_dir/venus-trial.json"
                        debug=compute_statistics,ordered_submit,ordered_record,ordered_batch,tess_execution
                        gallivm_perf= ;;
                    lavapipe)
                        icd="$probe_dir/lvp_icd.json"
                        debug=
                        # Keep the large software domain shader's cold compile inside the fence deadline.
                        gallivm_perf=nopt ;;
                esac
                for input in $inputs; do
                    status=0
                    log="$trial/variable-patch-$driver-$input.log"
                    (
                        cd "$probe_dir/variable-patch" || exit 1
                        case "$input" in
                            compact) set -- ;;
                            padded) set -- --padded-input ;;
                            native) set -- --native-input ;;
                            divisor[012]) set -- --instance-divisor "${input#divisor}" ;;
                        esac
                        timeout 75 env VK_DRIVER_FILES="$icd" VN_DEBUG="$debug" MESA_LOG_LEVEL=debug \
                            GALLIVM_PERF="$gallivm_perf" \
                            ./probe --runtime-patch-control-points "$@"
                    ) > "$log" 2>&1 || status=$?
                    cat "$log"
                    if [ "$driver" = venus ] && [ "$status" -eq 0 ]; then
                        case "$input" in
                            divisor[012]) replay='WINETONG_VENUS_TESSELLATION instances=4 batches=1 control=8 evaluation=160 clip_input=128 clip_output=128' ;;
                            *) replay='WINETONG_VENUS_TESSELLATION instances=1 batches=1 control=2 evaluation=40 clip_input=32 clip_output=32' ;;
                        esac
                        if [ "$(grep -Fc "$replay" "$log" || :)" -ne 2 ]; then status=1; fi
                        case "$input" in
                            native|divisor[012])
                                grep -Fq 'vertex-capture=1' "$log" &&
                                    grep -Fq 'record-nonindexed-direct' "$log" &&
                                    grep -Fq 'record-indexed-direct' "$log" || status=1 ;;
                        esac
                    fi
                    printf 'WINETONG_VK_VARIABLE_PATCH_EXIT driver=%s status=%d input=%s\n' "$driver" "$status" "$input"
                    if [ "$status" -ne 0 ]; then failures=$((failures + 1)); fi
                done
            done
        fi
        printf 'WINETONG_D3D11_TESS_DONE failures=%d\n' "$failures"
        exit "$((failures != 0))"
    fi
    if [ -x "$probe_dir/venus-tessellation" ]; then
        for mode in feedback direct software; do
            status=0
            icd="$probe_dir/venus-trial.json"
            perf=
            if [ "$mode" = direct ]; then perf=no_query_feedback; fi
            if [ "$mode" = software ]; then
                if [ ! -r "$probe_dir/lvp_icd.json" ]; then continue; fi
                icd="$probe_dir/lvp_icd.json"
            fi
            timeout 20 env VK_DRIVER_FILES="$icd" VN_PERF="$perf" "$probe_dir/venus-tessellation" \
                "$probe_dir/tess.vert.spv" "$probe_dir/tess.tesc.spv" \
                "$probe_dir/tess.tese.spv" "$probe_dir/tess.frag.spv" || status=$?
            printf 'WINETONG_VENUS_TESS_EXIT mode=%s status=%d\n' "$mode" "$status"
        done
        if [ -r "$probe_dir/tess-duplicate.tesc.spv" ]; then
            status=0
            timeout 20 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" "$probe_dir/venus-tessellation" \
                "$probe_dir/tess.vert.spv" "$probe_dir/tess-duplicate.tesc.spv" \
                "$probe_dir/tess.tese.spv" "$probe_dir/tess.frag.spv" || status=$?
            printf 'WINETONG_VENUS_TESS_EXIT mode=duplicate-domain status=%d\n' "$status"
        fi
        if [ -r "$probe_dir/dxvk.vert.spv" ]; then
            for mode in dxvk dxvk-inline dxvk-domain-tes dxvk-domain-tes-inline-control \
                dxvk-domain-tes-inline-evaluation dxvk-domain-tes-inline-pair \
                dxvk-constant dxvk-coords dxvk-optimized-tes dxvk-optimized-tcs; do
                hull=dxvk
                evaluation=dxvk
                args=--dxvk
                case "$mode" in
                    dxvk-inline) args=--dxvk-inline ;;
                    dxvk-domain-tes|dxvk-optimized-tcs) hull=$mode ;;
                    dxvk-domain-tes-inline-control) hull=dxvk-domain-tes; args=--dxvk-inline ;;
                    dxvk-domain-tes-inline-evaluation) hull=dxvk-domain-tes; args=--dxvk-inline-evaluation ;;
                    dxvk-domain-tes-inline-pair) hull=dxvk-domain-tes; args=--dxvk-inline-pair ;;
                    dxvk-constant|dxvk-coords|dxvk-optimized-tes) evaluation=$mode ;;
                esac
                if [ ! -r "$probe_dir/$hull.tesc.spv" ] || [ ! -r "$probe_dir/$evaluation.tese.spv" ]; then continue; fi
                status=0
                timeout 20 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" "$probe_dir/venus-tessellation" \
                    "$probe_dir/dxvk.vert.spv" "$probe_dir/$hull.tesc.spv" \
                    "$probe_dir/$evaluation.tese.spv" "$probe_dir/dxvk.frag.spv" "$args" || status=$?
                printf 'WINETONG_VENUS_TESS_EXIT mode=%s status=%d\n' "$mode" "$status"
            done
        fi
    fi
    if [ -r "$probe_dir/dxvk-statistics-indirect" ]; then
        for bits in 64 32; do
            run_d3d11_control "$bits" 11-tessellation-indirect venus
            if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11-tessellation-indirect lavapipe; fi
        done
        printf 'WINETONG_D3D11_TESS_DONE\n'
        exit 0
    fi
    for bits in 64 32; do
        run_d3d11_control "$bits" 11-tessellation venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11-tessellation lavapipe; fi
        if [ -r "$probe_dir/dxvk-statistics" ]; then
            run_d3d11_control "$bits" 11-tessellation-statistics venus
            if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11-tessellation-statistics lavapipe; fi
        fi
    done
    run_d3d11_control 64 11-tessellation-direct venus
    printf 'WINETONG_D3D11_TESS_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/d3d11-multistream-indirect" ]; then
    if [ -r "$probe_dir/xfb-layout" ]; then
        unset VN_PERF
        export WINETONG_XFB_COMPLETION_EVENT=1
        for driver in venus-baseline venus; do
            for isolated in split-draws split-without-empty; do
                run_d3d11_control 64 11-multistream-indirect "$driver" "$isolated"
            done
        done
        printf 'WINETONG_D3D11_XFB_ISOLATED_DONE\n'
        exit 0
    fi
    if [ -r "$probe_dir/xfb-submission" ]; then
        export WINETONG_XFB_COMPLETION_EVENT=1
        unset VN_PERF
        run_d3d11_control 64 11-multistream-indirect venus two-draws-same-stride default
        for perf in default no_cmd_batching no_async_queue_submit no_event_feedback,no_semaphore_feedback,no_query_feedback; do
            unset VN_PERF
            if [ "$perf" != default ]; then export VN_PERF="$perf"; fi
            run_d3d11_control 64 11-multistream-indirect venus split-draws "$perf"
        done
        unset VN_PERF
        for isolated in split-no-statistics split-without-empty; do
            run_d3d11_control 64 11-multistream-indirect venus "$isolated" default
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                run_d3d11_control 64 11-multistream-indirect lavapipe "$isolated" default
            fi
        done
        printf 'WINETONG_D3D11_XFB_ISOLATED_DONE\n'
        exit 0
    fi
    if [ -r "$probe_dir/xfb-isolated-cases" ]; then
        export WINETONG_XFB_COMPLETION_EVENT=1
        if [ -r "$probe_dir/xfb-draw-sequences" ]; then
            set -- first-draw-only second-draw-only two-draws-same-stride split-draws split-submissions
        else
            set -- indexed append append-no-statistics append-same-stride two-draws two-draws-same-stride
        fi
        for driver in venus lavapipe; do
            if [ "$driver" = lavapipe ] && [ ! -r "$probe_dir/lvp_icd.json" ]; then continue; fi
            for isolated do
                run_d3d11_control 64 11-multistream-indirect "$driver" "$isolated"
            done
        done
        printf 'WINETONG_D3D11_XFB_ISOLATED_DONE\n'
        exit 0
    fi
    if [ -r "$probe_dir/xfb-completion-event" ]; then export WINETONG_XFB_COMPLETION_EVENT=1; fi
    for bits in 64 32; do
        run_d3d11_control "$bits" 11-multistream venus
        run_d3d11_control "$bits" 11-multistream-indirect venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then
            run_d3d11_control "$bits" 11-multistream-indirect lavapipe
        fi
    done
    printf 'WINETONG_D3D11_MULTISTREAM_INDIRECT_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/d3d11-multistream" ]; then
    for bits in 64 32; do
        run_d3d11_control "$bits" 11-multistream venus
        run_d3d11_control "$bits" 11 venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_d3d11_control "$bits" 11-multistream lavapipe; fi
    done
    printf 'WINETONG_D3D11_MULTISTREAM_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/d3d10-reference" ]; then
    for driver in venus lavapipe; do
        if [ "$driver" = lavapipe ] && [ ! -r "$probe_dir/lvp_icd.json" ]; then continue; fi
        for bits in 64 32; do
            for mode in 10 10.0 blend16 blend blend8 blend8-depth; do
                run_d3d11_control "$bits" "$mode" "$driver"
            done
        done
    done
    printf 'WINETONG_D3D10_TRIAL_DONE\n'
    exit 0
fi

if [ -x "$probe_dir/venus-bcn-contract" ]; then
    run_bcn_contract /usr/local/libexec/winetong-venus.json native
    if [ -r "$probe_dir/venus-trial.json" ]; then
        run_bcn_contract "$probe_dir/venus-trial.json" venus-blocks
    fi
    if [ -f "$probe_dir/bcn/libbcn_layer.so" ]; then
        run_bcn_contract /usr/local/libexec/winetong-venus.json layer
        if [ -x "$probe_dir/venus-bcn-transfer" ]; then
            run_bcn_contract /usr/local/libexec/winetong-venus.json raw
        fi
    fi
    if [ -r "$probe_dir/lvp_icd.json" ]; then
        run_bcn_contract "$probe_dir/lvp_icd.json" native
    fi
fi

run_bcn_transfer() (
    driver=$1
    mode=$2
    status=0
    export VK_DRIVER_FILES="$driver"
    set -- "$probe_dir/venus-bcn-transfer"
    if [ "$mode" = layer ]; then
        export VK_LAYER_PATH="$probe_dir/bcn" VK_INSTANCE_LAYERS=VK_LAYER_BCN_BCnLayer
        export ENABLE_BCN_COMPUTE=1 BCN_COMPUTE_IMAGE_VIEW=0 BCN_RAW_TRANSFER=1
    elif [ "$mode" = venus-blocks ]; then
        export VN_DEBUG=bcn_transfer
        set -- "$@" --blocks
    elif [ "$mode" = venus-decode ] || [ "$mode" = software-decode ]; then
        if [ "$mode" = venus-decode ]; then export VN_DEBUG=bcn_decode; fi
        set -- "$@" --decode "$probe_dir/venus-bcn-state.spv"
    fi
    timeout 40 "$@" || status=$?
    printf 'WINETONG_BCN_TRANSFER_EXIT icd=%s mode=%s status=%d\n' "${driver##*/}" "$mode" "$status"
)

if [ -x "$probe_dir/venus-bcn-transfer" ]; then
    run_bcn_transfer /usr/local/libexec/winetong-venus.json native
    if [ -r "$probe_dir/venus-trial.json" ]; then
        run_bcn_transfer "$probe_dir/venus-trial.json" venus-blocks
        if [ -r "$probe_dir/venus-bcn-state.spv" ]; then
            run_bcn_transfer "$probe_dir/venus-trial.json" venus-decode
        fi
    fi
    if [ -f "$probe_dir/bcn/libbcn_layer.so" ]; then
        run_bcn_transfer /usr/local/libexec/winetong-venus.json layer
    fi
    if [ -r "$probe_dir/lvp_icd.json" ]; then
        if [ -r "$probe_dir/venus-bcn-state.spv" ]; then
            run_bcn_transfer "$probe_dir/lvp_icd.json" software-decode
        else
            run_bcn_transfer "$probe_dir/lvp_icd.json" native
        fi
    fi
fi

run_vk_viewport() (
    driver=$1
    mode=$2
    stage=$3
    shift 3
    options="$*"
    status=0
    case "$stage" in
        lowered-vertex)
            set -- "$probe_dir/viewport-native.spv" "$probe_dir/viewport-color.spv" "$mode" "$@" ;;
        lowered-geometry)
            set -- "$probe_dir/viewport-geometry.vert.spv" "$probe_dir/viewport-color.spv" "$mode" \
                "$probe_dir/viewport-native.geom.spv" "$@" ;;
        zero)
            set -- "$probe_dir/viewport-geometry.vert.spv" "$probe_dir/viewport-color.spv" "$mode" "$@" ;;
        geometry)
            set -- "$probe_dir/viewport-geometry.vert.spv" "$probe_dir/viewport-color.spv" "$mode" \
                "$probe_dir/viewport-$mode.geom.spv" "$@" ;;
        geometry-clip)
            set -- "$probe_dir/viewport-clip-input.vert.spv" "$probe_dir/viewport-color.spv" "$mode" \
                "$probe_dir/viewport-clip-input.geom.spv" "$@" ;;
        *)
            set -- "$probe_dir/viewport-$mode.spv" "$probe_dir/viewport-color.spv" "$mode" "$@" ;;
    esac
    timeout 25 env VK_DRIVER_FILES="$driver" "$probe_dir/venus-viewport-remap" "$@" || status=$?
    printf 'WINETONG_VK_VIEWPORT_EXIT icd=%s mode=%s status=%d stage=%s flags=%s\n' \
        "${driver##*/}" "$mode" "$status" "$stage" "$options"
)

if [ -x "$probe_dir/venus-viewport-remap" ]; then
    for stage in vertex geometry; do
        if [ "$stage" = geometry ] && [ ! -r "$probe_dir/viewport-geometry.vert.spv" ]; then continue; fi
        run_vk_viewport /usr/local/libexec/winetong-venus.json remap "$stage"
        if [ -r "$probe_dir/lvp_icd.json" ]; then
            run_vk_viewport "$probe_dir/lvp_icd.json" native "$stage"
            run_vk_viewport "$probe_dir/lvp_icd.json" remap "$stage"
        fi
    done
    if [ -r "$probe_dir/venus-trial.json" ]; then
        run_vk_viewport "$probe_dir/venus-trial.json" remap vertex
        run_vk_viewport "$probe_dir/venus-trial.json" remap vertex --copy2 --padded
        run_vk_viewport "$probe_dir/venus-trial.json" remap vertex --copy2 --separate --padded
        if [ -r "$probe_dir/viewport-geometry.vert.spv" ]; then
            run_vk_viewport "$probe_dir/venus-trial.json" remap geometry
            run_vk_viewport "$probe_dir/venus-trial.json" remap geometry --inline-vertex
            run_vk_viewport "$probe_dir/venus-trial.json" remap geometry --inline-geometry
            run_vk_viewport "$probe_dir/venus-trial.json" remap geometry --inline-vertex --inline-geometry
        fi
        if [ -r "$probe_dir/viewport-clip-input.geom.spv" ]; then
            run_vk_viewport "$probe_dir/venus-trial.json" remap geometry-clip
        fi
    fi
    if [ -r "$probe_dir/viewport-zero" ]; then
        for option in --static --with-count --inline-vertex; do
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                run_vk_viewport "$probe_dir/lvp_icd.json" zero zero "$option"
            fi
            VN_DEBUG="${VN_DEBUG:+$VN_DEBUG,}viewport_zero" \
                run_vk_viewport "$probe_dir/venus-trial.json" zero zero "$option"
        done
        # The diagnostic driver must stop before forwarding this shader to a
        # single-viewport renderer, where it could otherwise mis-render.
        VN_DEBUG="${VN_DEBUG:+$VN_DEBUG,}viewport_zero" \
            run_vk_viewport "$probe_dir/venus-trial.json" native geometry
    fi
    if [ -r "$probe_dir/viewport-lower" ]; then
        for stage in vertex geometry; do
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                run_vk_viewport "$probe_dir/lvp_icd.json" lowered "lowered-$stage"
            fi
            run_vk_viewport "$probe_dir/venus-trial.json" lowered "lowered-$stage"
            run_vk_viewport "$probe_dir/venus-trial.json" lowered "lowered-$stage" "--inline-$stage"
        done
    fi
    if [ -r "$probe_dir/viewport-runtime" ]; then
        VN_DEBUG="${VN_DEBUG:+$VN_DEBUG,}viewport_remap" \
            run_vk_viewport "$probe_dir/venus-trial.json" native geometry
        for option in --static --with-count --mixed; do
            if [ -r "$probe_dir/lvp_icd.json" ]; then
                run_vk_viewport "$probe_dir/lvp_icd.json" native geometry "$option"
            fi
            VN_DEBUG="${VN_DEBUG:+$VN_DEBUG,}viewport_remap" \
                run_vk_viewport "$probe_dir/venus-trial.json" native geometry "$option"
        done
        VN_DEBUG="${VN_DEBUG:+$VN_DEBUG,}viewport_remap" \
            run_vk_viewport "$probe_dir/venus-trial.json" native geometry --inline-vertex --inline-geometry
    fi
    if [ -r "$probe_dir/viewport-only" ]; then
        printf 'WINETONG_VK_VIEWPORT_DONE\n'
        exit 0
    fi
fi

if [ -r "$probe_dir/dxvk64-upstream.dll" ]; then
    for bits in 64 32; do
        run_dxvk dxvk$bits-upstream venus bc "$bits"
        if [ -r "$probe_dir/lvp_icd.json" ]; then
            run_dxvk dxvk$bits-upstream lavapipe bc "$bits"
        fi
    done
    if [ -r "$probe_dir/venus-trial.json" ]; then
        for bits in 64 32; do
            run_dxvk dxvk$bits-upstream venus-d3d9-trial bc "$bits"
            run_dxvk dxvk$bits-upstream venus-d3d9-trial bcn-matrix "$bits"
            run_dxvk dxvk$bits-upstream venus-d3d9-trial bcn-resources "$bits"
        done
        printf 'WINETONG_DXVK_UPSTREAM_DONE\n'
        if [ ! -r "$probe_dir/dxvk64-candidate.dll" ] && [ ! -x "$probe_dir/venus-stream-shaders" ]; then
            exit 0
        fi
    fi
fi

run_vk_stream() (
    mode=$1
    vertex=$2
    geometry=$3
    shift 3
    status=0
    printf 'WINETONG_VK_STREAM_START vertex=%s geometry=%s raster=%s\n' "${vertex##*/}" "${geometry##*/}" "$mode"
    timeout 30 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json \
        "$probe_dir/venus-stream-shaders" "$vertex" "$geometry" "$mode" "$@" || status=$?
    printf 'WINETONG_VK_STREAM_EXIT vertex=%s geometry=%s raster=%s status=%d\n' \
        "${vertex##*/}" "${geometry##*/}" "$mode" "$status"
)

stage_failures=0
if [ -x "$probe_dir/tess-stage/venus-tessellation-statistics" ]; then
    for icd in venus-trial lvp_icd; do
        if [ ! -r "$probe_dir/$icd.json" ]; then continue; fi
        status=0
        timeout 30 env VK_DRIVER_FILES="$probe_dir/$icd.json" \
            "$probe_dir/tess-stage/venus-tessellation-statistics" "$probe_dir/tess-stage" || status=$?
        printf 'WINETONG_VK_TESS_STAGE_EXIT icd=%s status=%d\n' "$icd" "$status"
        if [ "$status" != 0 ]; then stage_failures=$((stage_failures + 1)); fi
    done
    printf 'WINETONG_VK_TESS_STAGE_DONE failures=%d\n' "$stage_failures"
fi
if [ -r "$probe_dir/clipping-statistics.comp.spv" ]; then
    status=0
    timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" \
        "$probe_dir/venus-compute-statistics" clipping "$probe_dir/clipping-statistics.comp.spv" || status=$?
    printf 'WINETONG_VK_CLIPPING_REDUCTION_EXIT status=%d\n' "$status"
    if [ "$status" != 0 ]; then stage_failures=$((stage_failures + 1)); fi
fi
if [ "$stage_failures" != 0 ] && [ ! -x "$probe_dir/venus-ia-statistics" ] &&
   [ ! -x "$probe_dir/venus-compute-statistics" ]; then
    exit "$stage_failures"
fi

if [ -r "$probe_dir/tess-control-statistics" ] || [ -r "$probe_dir/tess-clipping-statistics" ]; then
    for mode in control clipping; do
        if [ ! -r "$probe_dir/tess-$mode-statistics" ]; then continue; fi
        failures=0
        tess_clip=0
        debug=compute_statistics,result
        label=WINETONG_VK_TESS_CONTROL
        if [ "$mode" = clipping ]; then
            tess_clip=1
            debug=compute_statistics,geometry_output,clipping_input,result
            label=WINETONG_VK_TESS_CLIPPING
        fi
        for icd in venus-trial lvp_icd; do
            if [ ! -r "$probe_dir/$icd.json" ]; then continue; fi
            status=0
            timeout 30 env VK_DRIVER_FILES="$probe_dir/$icd.json" VN_DEBUG="$debug" \
                WINETONG_TESS_CONTROL_STATISTICS=1 WINETONG_TESS_CLIPPING_STATISTICS="$tess_clip" \
                "$probe_dir/venus-tessellation" "$probe_dir/tess.vert.spv" "$probe_dir/tess.tesc.spv" \
                "$probe_dir/tess.tese.spv" "$probe_dir/tess.frag.spv" || status=$?
            printf '%s_EXIT icd=%s status=%d\n' "$label" "$icd" "$status"
            if [ "$status" != 0 ]; then failures=$((failures + 1)); fi
        done
        printf '%s_DONE failures=%d\n' "$label" "$failures"
        if [ "$failures" != 0 ]; then exit "$failures"; fi
    done
    if [ ! -x "$probe_dir/venus-ia-statistics" ] && [ ! -x "$probe_dir/venus-compute-statistics" ]; then exit "$stage_failures"; fi
fi

if [ -x "$probe_dir/venus-ia-statistics" ]; then
    failures=0
    run_ia_statistics || failures=$?
    if [ "$failures" != 0 ] || [ ! -x "$probe_dir/venus-compute-statistics" ]; then exit "$((failures + stage_failures))"; fi
fi

if [ -x "$probe_dir/venus-compute-statistics" ]; then
    failures=0
    for mode in direct indirect; do
        for profile in legacy ids; do
            status=0
            set -- "$probe_dir/compute-stats-fixed.spv" "$probe_dir/compute-stats-$profile.spv"
            if [ "$mode" = indirect ]; then set -- "$@" "$probe_dir/compute-stats-producer.spv"; fi
            timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=compute_statistics,result \
                "$probe_dir/venus-compute-statistics" trial "$@" || status=$?
            printf 'WINETONG_VK_COMPUTE_STATS_EXIT profile=%s mode=%s status=%d\n' "$profile" "$mode" "$status"
            if [ "$status" != 0 ]; then failures=$((failures + 1)); fi
        done
    done
    printf 'WINETONG_VK_COMPUTE_STATS_DONE failures=%d\n' "$failures"
    exit "$((failures + stage_failures))"
fi

if [ -x "$probe_dir/venus-load-none" ]; then
    failures=0
    for mode in elide retain-format native; do
        status=0
        timeout 30 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json \
            "$probe_dir/venus-load-none" "$mode" \
            "$probe_dir/load-none.vert.spv" "$probe_dir/load-none.frag.spv" || status=$?
        printf 'WINETONG_VK_LOAD_NONE_EXIT mode=%s status=%d\n' "$mode" "$status"
        if [ "$status" != 0 ] && { [ "$mode" = elide ] || [ "$status" != 77 ]; }; then
            failures=$((failures + 1))
        fi
    done
    if [ -r "$probe_dir/venus-trial.json" ]; then
        for mode in driver-inline driver-secondary; do
            for profile in color depth depth-stencil; do
                status=0
                timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=load_none,result \
                    MESA_LOG_LEVEL=debug "$probe_dir/venus-load-none" "$mode" \
                    "$probe_dir/load-none.vert.spv" "$probe_dir/load-none.frag.spv" "$profile" || status=$?
                printf 'WINETONG_VK_LOAD_NONE_EXIT mode=%s status=%d profile=%s\n' "$mode" "$status" "$profile"
                if [ "$status" != 0 ]; then failures=$((failures + 1)); fi
            done
        done
    fi
    printf 'WINETONG_VK_LOAD_NONE_DONE failures=%d\n' "$failures"
    exit "$failures"
fi

if [ -x "$probe_dir/venus-int64-varyings" ]; then
    failures=0
    for profile in baseline arrays arrays-local block-members block-base; do
        if [ ! -r "$probe_dir/int64-$profile.vert.spv" ]; then continue; fi
        status=0
        timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" VN_DEBUG=int64_lower,result \
            MESA_LOG_LEVEL=debug "$probe_dir/venus-int64-varyings" \
            "$probe_dir/int64-$profile.vert.spv" "$probe_dir/int64-$profile.frag.spv" || status=$?
        printf 'WINETONG_VK_INT64_VARYINGS_EXIT profile=%s status=%d\n' "$profile" "$status"
        if [ "$status" != 0 ]; then failures=$((failures + 1)); fi
    done
    printf 'WINETONG_VK_INT64_VARYINGS_DONE failures=%d\n' "$failures"
    exit "$failures"
fi

if [ -x "$probe_dir/venus-disjoint-formats" ]; then
    status=0
    timeout 30 env VK_DRIVER_FILES="$probe_dir/venus-trial.json" \
        "$probe_dir/venus-disjoint-formats" || status=$?
    printf 'WINETONG_VK_DISJOINT_FORMAT_EXIT status=%d\n' "$status"
    exit "$status"
fi

if [ -x "$probe_dir/venus-index-range" ]; then
    failures=0
    for backend in venus lavapipe; do
        case "$backend" in
            venus) icd="$probe_dir/venus-trial.json" ;;
            lavapipe) icd="$probe_dir/lvp_icd.json" ;;
        esac
        if [ ! -r "$icd" ]; then continue; fi
        set -- bounded empty
        if [ "$backend" = venus ] && [ -r "$probe_dir/null-index" ]; then
            set -- "$@" null-legacy null-u16 null-indirect
        fi
        for range do
            status=0
            debug=
            case "$range" in null-*) debug=null_index,result ;; esac
            timeout 30 env VK_DRIVER_FILES="$icd" VN_DEBUG="$debug" MESA_LOG_LEVEL=debug \
                "$probe_dir/venus-index-range" \
                "$probe_dir/index-reference.spv" - index-range "$range" || status=$?
            printf 'WINETONG_VK_INDEX_RANGE_EXIT backend=%s case=%s status=%d\n' "$backend" "$range" "$status"
            if [ "$status" != 0 ]; then failures=$((failures + 1)); fi
        done
    done
    printf 'WINETONG_VK_INDEX_RANGE_DONE failures=%d\n' "$failures"
    exit "$failures"
fi

run_vk_blend() (
    driver=$1
    shader=$2
    mode=$3
    status=0
    timeout 30 env VK_DRIVER_FILES="$driver" "$probe_dir/venus-blend-attachments" \
        "$probe_dir/venus-blend-attachments.vert.spv" "$probe_dir/$shader" "$mode" || status=$?
    printf 'WINETONG_VK_BLEND_EXIT icd=%s mode=%s status=%d\n' "${driver##*/}" "$mode" "$status"
)

run_vk_blend_writeback() (
    driver=$1
    mode=$2
    status=0
    if [ "$mode" = driver ]; then export VN_DEBUG=blend_pipeline; fi
    timeout 30 env VK_DRIVER_FILES="$driver" \
        "$probe_dir/venus-blend-writeback" "$probe_dir" "$mode" || status=$?
    printf 'WINETONG_VK_BLEND_WRITEBACK_EXIT icd=%s mode=%s status=%d\n' "${driver##*/}" "$mode" "$status"
)

if [ -x "$probe_dir/venus-blend-attachments" ]; then
    run_vk_blend /usr/local/libexec/winetong-venus.json venus-blend-mrt.frag.spv split
    if [ -r "$probe_dir/lvp_icd.json" ]; then
        run_vk_blend "$probe_dir/lvp_icd.json" venus-blend-native.frag.spv native
        run_vk_blend "$probe_dir/lvp_icd.json" venus-blend-mrt.frag.spv split
    fi
    if [ -x "$probe_dir/venus-blend-writeback" ]; then
        run_vk_blend_writeback /usr/local/libexec/winetong-venus.json split
        if [ -r "$probe_dir/venus-trial.json" ]; then
            run_vk_blend_writeback "$probe_dir/venus-trial.json" driver
        fi
        if [ -r "$probe_dir/lvp_icd.json" ]; then
            run_vk_blend_writeback "$probe_dir/lvp_icd.json" native
            run_vk_blend_writeback "$probe_dir/lvp_icd.json" split
        fi
    fi
    if [ ! -x "$probe_dir/venus-stream-shaders" ] && [ ! -r "$probe_dir/dxvk64-candidate.dll" ]; then
        printf 'WINETONG_DXVK_MATRIX_DONE\n'
        exit 0
    fi
fi

if [ -x "$probe_dir/venus-stream-shaders" ]; then
    for mode in discard raster; do
        run_vk_stream "$mode" "$probe_dir/reference.spv" -
        run_vk_stream "$mode" "$probe_dir/vertex.spv" "$probe_dir/geometry.spv"
        if [ -r "$probe_dir/geometry-stream-zero.spv" ]; then
            run_vk_stream "$mode" "$probe_dir/reference.spv" "$probe_dir/geometry-stream-zero.spv" --stream-zero
        fi
        if [ -r "$probe_dir/geometry-lowered.spv" ]; then
            run_vk_stream "$mode" "$probe_dir/reference.spv" "$probe_dir/geometry-lowered.spv"
        fi
        if [ -r "$probe_dir/geometry-linked.spv" ]; then
            run_vk_stream "$mode" "$probe_dir/vertex.spv" "$probe_dir/geometry-linked.spv"
            run_vk_stream "$mode" "$probe_dir/vertex-alt.spv" "$probe_dir/geometry-alt-linked.spv"
        fi
        if [ -r "$probe_dir/geometry-linked-stream-zero.spv" ]; then
            run_vk_stream "$mode" "$probe_dir/vertex.spv" "$probe_dir/geometry-linked-stream-zero.spv" --stream-zero
        fi
    done
    if [ ! -r "$probe_dir/dxvk64-candidate.dll" ]; then
        if [ -x "$probe_dir/venus-features" ]; then run_vk_features; fi
        printf 'WINETONG_DXVK_MATRIX_DONE\n'
        exit 0
    fi
fi

if [ -r "$probe_dir/wow64-thread.exe" ]; then
    cp "$probe_dir/wow64-thread.exe" "$trial/"
    status=0
    timeout 30 wine "C:\\$(basename "$trial")\\wow64-thread.exe" || status=$?
    printf 'WINETONG_WOW64_THREAD_EXIT status=%d\n' "$status"
    run_case 32 gl serial both
    if [ -x "$probe_dir/strace" ]; then run_case 32 gl trace both; fi
    exit 0
fi

if [ -r "$probe_dir/dxvk64-candidate.dll" ]; then
    if [ -r "$probe_dir/vulkan-format64.exe" ]; then
        for bits in 64 32; do
            cp "$probe_dir/vulkan-format$bits.exe" "$trial/"
            run_vk_formats "$bits" native
            run_vk_formats "$bits" bcn
        done
    fi
    run_dxvk dxvk64-candidate venus bcn-matrix 64
    run_dxvk dxvk32-candidate venus bcn-matrix 32
    run_dxvk dxvk64-candidate venus bcn-resources 64
    run_dxvk dxvk32-candidate venus bcn-resources 32
    if [ -r "$probe_dir/d3d11/d3d11-device-probe.exe" ]; then
        run_d3d11 native
        run_d3d11 bcn
    fi
    if [ -r "$probe_dir/stream64/stream.exe" ]; then
        for bits in 64 32; do
            run_d3d11_control "$bits" 10
            run_d3d11_control "$bits" 10.1
            run_d3d11_control "$bits" blend
        done
        run_d3d11_control 64 11
    fi
    if [ -x "$probe_dir/venus-features" ]; then run_vk_features; fi
    printf 'WINETONG_DXVK_MATRIX_DONE\n'
    exit 0
fi

if [ -r "$probe_dir/dxvk.dll" ]; then
    if [ -r "$probe_dir/bcn/libbcn_layer.so" ]; then
        run_case 64 gl native bc
        run_dxvk dxvk venus bc
        run_dxvk dxvk venus bcn
        printf 'WINETONG_BCN_CHECK_DONE\n'
        exit 0
    fi
    if [ -x "$probe_dir/venus-features" ]; then
        run_vk_features
        for library in dxvk dxvk-legacy; do
            if [ ! -r "$probe_dir/$library.dll" ]; then continue; fi
            run_dxvk "$library" venus api-dump
            run_dxvk "$library" venus validation
        done
        printf 'WINETONG_VK_FEATURE_CHECK_DONE\n'
        exit 0
    fi
    if [ -x "$probe_dir/venus-guest" ]; then
        status=0
        timeout 50 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json \
            "$probe_dir/venus-guest" --offscreen || status=$?
        printf 'WINETONG_VULKAN_LAYER native status=%d\n' "$status"
        cp "$probe_dir/gpu-vulkan.exe" "$trial/"
        status=0
        timeout 70 env VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json \
            wine "C:\\$(basename "$trial")\\gpu-vulkan.exe" || status=$?
        printf 'WINETONG_VULKAN_LAYER win32 status=%d\n' "$status"
    fi
    run_case 64 gl native both
    run_case 64 vulkan native readback
    if [ -r "$probe_dir/lvp_icd.json" ]; then run_case 64 vulkan software readback; fi
    for library in dxvk dxvk-legacy; do
        if [ ! -r "$probe_dir/$library.dll" ]; then continue; fi
        run_dxvk "$library" venus
        if [ -r "$probe_dir/lvp_icd.json" ]; then run_dxvk "$library" lavapipe; fi
    done
    printf 'WINETONG_DXVK_DONE\n'
    exit 0
fi

run_case 64 gl native both
run_case 64 vulkan native present
run_case 64 vulkan native readback
run_case 32 gl native both
run_case 32 vulkan native both
run_case 32 gl software both
if [ -r "$probe_dir/lvp_icd.json" ]; then
    run_case 64 vulkan software readback
    run_case 32 vulkan software readback
fi
if [ -x "$probe_dir/strace" ]; then
    run_case 32 gl trace both
fi
SH
chmod 0755 "$ramdisk/run-d3d9"
cat >> "$ramdisk/files" <<'CPIO'
dir /payload/run 0755 0 0
dir /payload/run/winetong-d3d9 0755 0 0
file /payload/run/winetong-d3d9/run run-d3d9 0755 0 0
file /payload/run/winetong-d3d9/d3d9-probe64.exe d3d9-probe64.exe 0644 0 0
file /payload/run/winetong-d3d9/d3d9-probe32.exe d3d9-probe32.exe 0644 0 0
CPIO
if [[ ${WINETONG_D3D9_FOCUS_WOW64:-0} == 1 ]]; then
    printf 'file /payload/run/winetong-d3d9/wow64-thread.exe wow64-thread.exe 0644 0 0\n' \
        >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_D3D9_VK_PROBES:-} ]]; then
    file -b "$WINETONG_D3D9_VK_PROBES/venus-guest" | grep -Eq '^ELF 64-bit.*x86-64'
    file -b "$WINETONG_D3D9_VK_PROBES/gpu-vulkan.exe" | grep -Eq '^PE32\+.*x86-64'
    install -m 0755 "$WINETONG_D3D9_VK_PROBES/venus-guest" "$ramdisk/venus-guest"
    install -m 0644 "$WINETONG_D3D9_VK_PROBES/gpu-vulkan.exe" "$ramdisk/gpu-vulkan.exe"
    cat >> "$ramdisk/files" <<'CPIO'
file /payload/run/winetong-d3d9/venus-guest venus-guest 0755 0 0
file /payload/run/winetong-d3d9/gpu-vulkan.exe gpu-vulkan.exe 0644 0 0
CPIO
fi
if [[ -n ${WINETONG_D3D9_VK_FEATURE_PROBE:-} ]]; then
    file -b "$WINETONG_D3D9_VK_FEATURE_PROBE" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$WINETONG_D3D9_VK_FEATURE_PROBE" "$ramdisk/venus-features"
    printf 'file /payload/run/winetong-d3d9/venus-features venus-features 0755 0 0\n' >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_VK_IA_STATS_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Input assembly statistics requires a candidate Venus ICD}"
    ia=$WINETONG_VK_IA_STATS_DIR
    file -b "$ia/venus-ia-statistics" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$ia/venus-ia-statistics" "$ramdisk/"
    printf 'file /payload/run/winetong-d3d9/venus-ia-statistics venus-ia-statistics 0755 0 0\n' >> "$ramdisk/files"
    ia_shaders=(ia-stats.frag.spv ia-stats.comp.spv)
    if [[ ${WINETONG_VK_IA_ORDINARY_STATISTICS:-0} = 1 ]]; then
        ia_shaders+=(ia-stats-ordinary.vert.spv)
    else
        ia_shaders+=(ia-stats.vert.spv ia-stats-fragment.frag.spv ia-stats-fragment-legacy.frag.spv)
    fi
    if [[ ${WINETONG_VK_IA_COUNTED_LARGE_STATISTICS:-0} = 1 ]]; then
        test "${WINETONG_VK_IA_ORDINARY_STATISTICS:-0}" = 1
        ia_shaders+=(ia-stats-fragment.frag.spv)
        : > "$ramdisk/ia-counted-large-statistics"
        printf 'file /payload/run/winetong-d3d9/ia-counted-large-statistics ia-counted-large-statistics 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_IA_COUNTED_DRAW_INDEX:-0} = 1 ]]; then
        test -r "$ramdisk/ia-counted-large-statistics"
        ia_shaders+=(ia-stats-draw-index.vert.spv ia-stats-draw-index.frag.spv)
        : > "$ramdisk/ia-counted-draw-index"
        printf 'file /payload/run/winetong-d3d9/ia-counted-draw-index ia-counted-draw-index 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_IA_COUNTED_INSTANCE_BATCHES:-0} = 1 ]]; then
        test -r "$ramdisk/ia-counted-draw-index"
        ia_shaders+=(ia-stats-instance-batches.vert.spv ia-stats-instance-batches.frag.spv)
        : > "$ramdisk/ia-counted-instance-batches"
        printf 'file /payload/run/winetong-d3d9/ia-counted-instance-batches ia-counted-instance-batches 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_IA_COUNTED_INSTANCE_INPUTS:-0} = 1 ]]; then
        test -r "$ramdisk/ia-counted-instance-batches"
        ia_shaders+=(ia-stats-instance-inputs.vert.spv)
        : > "$ramdisk/ia-counted-instance-inputs"
        printf 'file /payload/run/winetong-d3d9/ia-counted-instance-inputs ia-counted-instance-inputs 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ -f "$ia/ia-stats.geom.spv" ]]; then ia_shaders+=(ia-stats.geom.spv ia-stats-geometry.frag.spv); fi
    if [[ -f "$ia/ia-stats-output.geom.spv" ]]; then ia_shaders+=(ia-stats-output.geom.spv); fi
    if [[ -f "$ia/ia-stats-clipping.geom.spv" ]]; then ia_shaders+=(ia-stats-clipping.geom.spv); fi
    for name in "${ia_shaders[@]}"; do
        install -m 0644 "$ia/$name" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
    if [[ ${WINETONG_VK_IA_ORDINARY_STATISTICS:-0} = 1 ]]; then
        : > "$ramdisk/ia-ordinary-statistics"
        printf 'file /payload/run/winetong-d3d9/ia-ordinary-statistics ia-ordinary-statistics 0644 0 0
' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_IA_COUNTED_STATISTICS:-0} = 1 ]]; then
        test -f "$ramdisk/ia-ordinary-statistics"
        : > "$ramdisk/ia-counted-statistics"
        printf 'file /payload/run/winetong-d3d9/ia-counted-statistics ia-counted-statistics 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_IA_INDIVIDUAL_DRAWS:-0} = 1 ]]; then
        test -f "$ia/ia-stats.geom.spv"
        : > "$ramdisk/ia-individual-draws"
        printf 'file /payload/run/winetong-d3d9/ia-individual-draws ia-individual-draws 0644 0 0\n' >> "$ramdisk/files"
    fi
fi
if [[ -n ${WINETONG_VK_COMPUTE_STATS_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Compute statistics requires a candidate Venus ICD}"
    stats=$WINETONG_VK_COMPUTE_STATS_DIR
    file -b "$stats/venus-compute-statistics" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$stats/venus-compute-statistics" "$ramdisk/"
    printf 'file /payload/run/winetong-d3d9/venus-compute-statistics venus-compute-statistics 0755 0 0\n' >> "$ramdisk/files"
    for profile in fixed legacy ids producer; do
        name="compute-stats-$profile.spv"
        install -m 0644 "$stats/$name" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_VK_CLIPPING_STATISTICS_SPV:-} ]]; then
    test -x "$ramdisk/venus-compute-statistics"
    test -f "$ramdisk/ia-stats-clipping.geom.spv"
    name=clipping-statistics.comp.spv
    install -m 0644 "$WINETONG_VK_CLIPPING_STATISTICS_SPV" "$ramdisk/$name"
    printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_VK_LOAD_NONE_DIR:-} ]]; then
    dir=$WINETONG_VK_LOAD_NONE_DIR
    file -b "$dir/venus-load-none" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$dir/venus-load-none" "$ramdisk/venus-load-none"
    printf 'file /payload/run/winetong-d3d9/venus-load-none venus-load-none 0755 0 0\n' >> "$ramdisk/files"
    for stage in vert frag; do
        name="load-none.$stage.spv"
        install -m 0644 "$dir/$name" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_VK_INT64_VARYINGS_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?The Int64 interface probe requires a candidate Venus ICD}"
    varyings=$WINETONG_VK_INT64_VARYINGS_DIR
    file -b "$varyings/venus-int64-varyings" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$varyings/venus-int64-varyings" "$ramdisk/venus-int64-varyings"
    printf 'file /payload/run/winetong-d3d9/venus-int64-varyings venus-int64-varyings 0755 0 0\n' >> "$ramdisk/files"
    profiles=(baseline arrays arrays-local)
    for profile in block-members block-base; do
        if [[ -f "$varyings/int64-$profile.vert.spv" || -f "$varyings/int64-$profile.frag.spv" ]]; then
            profiles+=("$profile")
        fi
    done
    for profile in "${profiles[@]}"; do
        for stage in vert frag; do
            name="int64-$profile.$stage.spv"
            install -m 0644 "$varyings/$name" "$ramdisk/"
            printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
        done
    done
fi
if [[ -n ${WINETONG_VK_DISJOINT_FORMAT_PROBE:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?The disjoint format probe requires a candidate Venus ICD}"
    file -b "$WINETONG_VK_DISJOINT_FORMAT_PROBE" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$WINETONG_VK_DISJOINT_FORMAT_PROBE" "$ramdisk/venus-disjoint-formats"
    printf 'file /payload/run/winetong-d3d9/venus-disjoint-formats venus-disjoint-formats 0755 0 0\n' >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_VK_INDEX_RANGE_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?The index range probe requires a candidate Venus ICD}"
    index_probe=$WINETONG_VK_INDEX_RANGE_DIR
    file -b "$index_probe/venus-stream-shaders" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$index_probe/venus-stream-shaders" "$ramdisk/venus-index-range"
    install -m 0644 "$index_probe/index-reference.spv" "$ramdisk/index-reference.spv"
    cat >> "$ramdisk/files" <<'CPIO'
file /payload/run/winetong-d3d9/venus-index-range venus-index-range 0755 0 0
file /payload/run/winetong-d3d9/index-reference.spv index-reference.spv 0644 0 0
CPIO
    if [[ ${WINETONG_VK_TRIAL_NULL_INDEX:-0} == 1 ]]; then
        touch "$ramdisk/null-index"
        printf 'file /payload/run/winetong-d3d9/null-index null-index 0644 0 0\n' >> "$ramdisk/files"
    fi
fi
if [[ -n ${WINETONG_VK_QUEUE_PROBE:-} ]]; then
    file -b "$WINETONG_VK_QUEUE_PROBE" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$WINETONG_VK_QUEUE_PROBE" "$ramdisk/venus-queues"
    printf 'file /payload/run/winetong-d3d9/venus-queues venus-queues 0755 0 0\n' >> "$ramdisk/files"
fi
vk_layers=()
if [[ -n ${WINETONG_D3D9_VK_FEATURE_PROBE:-} && -z ${WINETONG_VK_STREAM_DIR:-} &&
      -z ${WINETONG_DXVK_XFB_RASTER_REFERENCE:-} ]]; then
    vk_layers=(VkLayer_api_dump VkLayer_khronos_validation)
    install -m 0644 "$tests/summarize-vulkan-features.awk" "$ramdisk/summarize-vulkan-features.awk"
    printf 'file /payload/run/winetong-d3d9/summarize-vulkan-features.awk summarize-vulkan-features.awk 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ ${WINETONG_DXVK_MSAA_QUERY_TRACE:-0} == 1 ]]; then
    if (( ${#vk_layers[@]} == 0 )); then vk_layers=(VkLayer_api_dump); fi
    install -m 0644 "$tests/summarize-msaa-query.awk" "$ramdisk/summarize-msaa-query.awk"
    printf 'file /payload/run/winetong-d3d9/summarize-msaa-query.awk summarize-msaa-query.awk 0644 0 0\n' >> "$ramdisk/files"
fi
if (( ${#vk_layers[@]} )); then
    layers=${WINETONG_D3D9_VK_LAYER_DIR:?Vulkan diagnostics require the selected API dump or validation layer files}
    printf 'dir /payload/run/winetong-d3d9/layers 0755 0 0\n' >> "$ramdisk/files"
    for layer in "${vk_layers[@]}"; do
        file -b "$layers/lib$layer.so" | grep -Eq '^ELF 64-bit.*x86-64'
        for name in "lib$layer.so" "$layer.json"; do
            install -m 0644 "$layers/$name" "$ramdisk/$name"
            printf 'file /payload/run/winetong-d3d9/layers/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
        done
    done
fi
if [[ -n ${WINETONG_D3D9_DXVK_DLL:-} ]]; then
    for entry in dxvk dxvk-legacy; do
        dll=$WINETONG_D3D9_DXVK_DLL
        if [[ $entry == dxvk-legacy ]]; then dll=${WINETONG_D3D9_DXVK_LEGACY_DLL:-}; fi
        if [[ -z $dll ]]; then continue; fi
        file -b -- "$dll" | grep -Eq '^PE32\+.*DLL.*x86-64'
        install -m 0644 "$dll" "$ramdisk/$entry.dll"
        printf 'file /payload/run/winetong-d3d9/%s.dll %s.dll 0644 0 0\n' "$entry" "$entry" \
            >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_D3D9_BCN_DIR:-} ]]; then
    test -n "${WINETONG_D3D9_DXVK_DLL:-${WINETONG_D3D9_DXVK_CANDIDATE:-${WINETONG_VK_BCN_CONTRACT:-${WINETONG_VK_BCN_TRANSFER:?BCn diagnostics require a DXVK D3D9 DLL or a Vulkan BCn probe}}}}"
    bcn=$WINETONG_D3D9_BCN_DIR
    file -b -- "$bcn/libbcn_layer.so" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0644 "$bcn/libbcn_layer.so" "$ramdisk/libbcn_layer.so"
    install -m 0644 "$bcn/libbcn_layer.json" "$ramdisk/libbcn_layer.json"
    install -m 0644 "$bcn/LICENSE" "$ramdisk/bcn-LICENSE"
    cat >> "$ramdisk/files" <<'CPIO'
dir /payload/run/winetong-d3d9/bcn 0755 0 0
file /payload/run/winetong-d3d9/bcn/libbcn_layer.so libbcn_layer.so 0644 0 0
file /payload/run/winetong-d3d9/bcn/libbcn_layer.json libbcn_layer.json 0644 0 0
file /payload/run/winetong-d3d9/bcn/LICENSE bcn-LICENSE 0644 0 0
CPIO
fi
if [[ -n ${WINETONG_VK_BCN_CONTRACT:-} ]]; then
    file -b -- "$WINETONG_VK_BCN_CONTRACT" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$WINETONG_VK_BCN_CONTRACT" "$ramdisk/venus-bcn-contract"
    printf 'file /payload/run/winetong-d3d9/venus-bcn-contract venus-bcn-contract 0755 0 0\n' \
        >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_VK_BCN_TRANSFER:-} ]]; then
    file -b -- "$WINETONG_VK_BCN_TRANSFER" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$WINETONG_VK_BCN_TRANSFER" "$ramdisk/venus-bcn-transfer"
    printf 'file /payload/run/winetong-d3d9/venus-bcn-transfer venus-bcn-transfer 0755 0 0\n' \
        >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_VK_BCN_STATE_SPV:-} ]]; then
    test -n "${WINETONG_VK_BCN_TRANSFER:?The BCn sampling probe requires venus-bcn-transfer}"
    install -m 0644 "$WINETONG_VK_BCN_STATE_SPV" "$ramdisk/venus-bcn-state.spv"
    printf 'file /payload/run/winetong-d3d9/venus-bcn-state.spv venus-bcn-state.spv 0644 0 0\n' \
        >> "$ramdisk/files"
fi
stage_venus_icd() {
    local directory=$1 name=$2
    file -b -- "$directory/libvulkan_virtio.so" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0644 "$directory/libvulkan_virtio.so" "$ramdisk/$name.so"
    python3 - "$directory/virtio_icd.json" "$ramdisk/$name.json" <<'PY'
import json
import sys
from pathlib import Path

src, dst = map(Path, sys.argv[1:])
data = json.loads(src.read_text())
data['ICD']['library_path'] = './' + dst.with_suffix('.so').name
dst.write_text(json.dumps(data) + '\n')
PY
    for suffix in so json; do
        printf 'file /payload/run/winetong-d3d9/%s.%s %s.%s 0644 0 0\n' \
            "$name" "$suffix" "$name" "$suffix" >> "$ramdisk/files"
    done
}
if [[ -n ${WINETONG_TEST_VENUS_ICD_DIR:-} ]]; then
    venus=$WINETONG_TEST_VENUS_ICD_DIR
    stage_venus_icd "$venus" venus-trial
    if [[ -f $venus/LICENSE.tessellation-domain ]]; then
        install -m 0644 "$venus/LICENSE.tessellation-domain" "$ramdisk/venus-tessellation-LICENSE"
        printf 'file /payload/run/winetong-d3d9/venus-tessellation-LICENSE venus-tessellation-LICENSE 0644 0 0\n' \
            >> "$ramdisk/files"
    fi
    if [[ -f $venus/LICENSE.bcn-shaders ]]; then
        install -m 0644 "$venus/LICENSE.bcn-shaders" "$ramdisk/venus-BCn-LICENSE"
        printf 'file /payload/run/winetong-d3d9/venus-BCn-LICENSE venus-BCn-LICENSE 0644 0 0\n' \
            >> "$ramdisk/files"
    fi
fi
if [[ -n ${WINETONG_VK_VIEWPORT_DIR:-} ]]; then
    viewport=$WINETONG_VK_VIEWPORT_DIR
    file -b "$viewport/venus-viewport-remap" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$viewport/venus-viewport-remap" "$ramdisk/venus-viewport-remap"
    printf 'file /payload/run/winetong-d3d9/venus-viewport-remap venus-viewport-remap 0755 0 0\n' \
        >> "$ramdisk/files"
    shaders=(viewport-native.spv viewport-remap.spv viewport-color.spv)
    if [[ -f $viewport/viewport-geometry.vert.spv ]]; then
        shaders+=(viewport-geometry.vert.spv viewport-native.geom.spv viewport-remap.geom.spv)
    fi
    if [[ -f $viewport/viewport-clip-input.vert.spv ]]; then
        shaders+=(viewport-clip-input.vert.spv viewport-clip-input.geom.spv)
    fi
    for name in "${shaders[@]}"; do
        install -m 0644 "$viewport/$name" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
    if [[ ${WINETONG_VK_VIEWPORT_ONLY:-0} == 1 ]]; then
        touch "$ramdisk/viewport-only"
        printf 'file /payload/run/winetong-d3d9/viewport-only viewport-only 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_VIEWPORT_ZERO:-0} == 1 ]]; then
        test -f "$ramdisk/viewport-geometry.vert.spv"
        test -f "$ramdisk/venus-trial.json"
        touch "$ramdisk/viewport-zero"
        printf 'file /payload/run/winetong-d3d9/viewport-zero viewport-zero 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_VIEWPORT_LOWER:-0} == 1 ]]; then
        test -f "$ramdisk/viewport-native.geom.spv"
        test -f "$ramdisk/venus-trial.json"
        touch "$ramdisk/viewport-lower"
        printf 'file /payload/run/winetong-d3d9/viewport-lower viewport-lower 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_VIEWPORT_RUNTIME:-0} == 1 ]]; then
        test -f "$ramdisk/viewport-native.geom.spv"
        test -f "$ramdisk/venus-trial.json"
        touch "$ramdisk/viewport-runtime"
        printf 'file /payload/run/winetong-d3d9/viewport-runtime viewport-runtime 0644 0 0\n' >> "$ramdisk/files"
    fi
fi
if [[ -n ${WINETONG_DXVK_REFERENCE_DIR:-} ]]; then
    reference=$(realpath -e -- "$WINETONG_DXVK_REFERENCE_DIR")
    (cd "$reference" && sha256sum -c "$tests/../graphics/dxvk/release-2.6.2.sha256")
    for bits in 64 32; do
        name=dxvk$bits-upstream.dll
        install -m 0644 "$reference/x$bits/d3d9.dll" "$ramdisk/$name"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_D3D9_DXVK_CANDIDATE:-} ]]; then
    test -n "${WINETONG_D3D9_BCN_DIR:?The D3D9 matrix requires a BCn layer}"
    candidate=$WINETONG_D3D9_DXVK_CANDIDATE
    file -b "$candidate/x64/d3d9.dll" | grep -Eq '^PE32\+.*DLL.*x86-64'
    file -b "$candidate/x32/d3d9.dll" | grep -Eq '^PE32 .*DLL.*Intel 80386'
    for bits in 64 32; do
        name=dxvk$bits-candidate.dll
        install -m 0644 "$candidate/x$bits/d3d9.dll" "$ramdisk/$name"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
    for license in LICENSE.dxvk LICENSE.libdisplay-info; do
        install -m 0644 "$candidate/$license" "$ramdisk/$license"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$license" "$license" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_DXVK_D3D11_DIR:-} ]]; then
    d3d11=$WINETONG_DXVK_D3D11_DIR
    "${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}" -O2 -s -std=c11 -Wall -Wextra -Werror \
        -o "$ramdisk/d3d11-device-probe.exe" "$tests/d3d11-device-probe.c" -ld3d11
    for name in d3d11.dll dxgi.dll; do
        file -b "$d3d11/$name" | grep -Eq '^PE32\+.*DLL.*x86-64'
        install -m 0644 "$d3d11/$name" "$ramdisk/$name"
    done
    cat >> "$ramdisk/files" <<'CPIO'
dir /payload/run/winetong-d3d9/d3d11 0755 0 0
file /payload/run/winetong-d3d9/d3d11/d3d11.dll d3d11.dll 0644 0 0
file /payload/run/winetong-d3d9/d3d11/dxgi.dll dxgi.dll 0644 0 0
file /payload/run/winetong-d3d9/d3d11/d3d11-device-probe.exe d3d11-device-probe.exe 0644 0 0
CPIO
fi
if [[ -n ${WINETONG_D3D9_FORMAT_HEADERS:-} ]]; then
    test -n "${WINETONG_D3D9_DXVK_CANDIDATE:?The format comparison requires a D3D9 candidate}"
    for bits in 64 32; do
        cc=${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}
        if [[ $bits == 32 ]]; then cc=${WINETONG_PE32_CC:-i686-w64-mingw32-clang}; fi
        name=vulkan-format$bits.exe
        "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -I "$WINETONG_D3D9_FORMAT_HEADERS" \
            -o "$ramdisk/$name" "$tests/vulkan-format-probe.c"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_D3D9_LVP_ROOT:-} ]]; then
    lvp="$WINETONG_D3D9_LVP_ROOT/usr/lib/x86_64-linux-gnu/libvulkan_lvp.so"
    file -b "$lvp" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0644 "$lvp" "$ramdisk/libvulkan_lvp.so"
    python3 - "$WINETONG_D3D9_LVP_ROOT/usr/share/vulkan/icd.d/lvp_icd.json" "$ramdisk/lvp_icd.json" <<'PY'
import json
from pathlib import Path
import sys

icd = json.loads(Path(sys.argv[1]).read_text())
if Path(icd['ICD']['library_path']).name != 'libvulkan_lvp.so':
    raise SystemExit('The software Vulkan ICD must be lavapipe')
icd['ICD']['library_path'] = '/run/winetong-d3d9/libvulkan_lvp.so'
Path(sys.argv[2]).write_text(json.dumps(icd) + '\n')
PY
    cat >> "$ramdisk/files" <<'CPIO'
file /payload/run/winetong-d3d9/libvulkan_lvp.so libvulkan_lvp.so 0644 0 0
file /payload/run/winetong-d3d9/lvp_icd.json lvp_icd.json 0644 0 0
CPIO
fi
stream_dll_dir=${WINETONG_DXVK_STREAM_CANDIDATE:-}
reference_dir=${WINETONG_DXVK_D3D10_REFERENCE:-}
reference_version=2.6.2
indirect=${WINETONG_DXVK_D3D11_INDIRECT:-0}
present=${WINETONG_DXVK_D3D11_PRESENT:-0}
tessellation=${WINETONG_DXVK_D3D11_TESSELLATION:-0}
viewport=${WINETONG_DXVK_D3D11_VIEWPORT:-0}
if [[ -n ${WINETONG_VK_VERTEX_UAV_DIR:-} ]]; then
    vertex_uav=$WINETONG_VK_VERTEX_UAV_DIR
    file -b "$vertex_uav/venus-vertex-uav" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$vertex_uav/venus-vertex-uav" "$ramdisk/"
    printf 'file /payload/run/winetong-d3d9/venus-vertex-uav venus-vertex-uav 0755 0 0\n' >> "$ramdisk/files"
    for shader in vertex-uav-native.vert.spv vertex-uav-replay.vert.spv vertex-uav.comp.spv vertex-uav.frag.spv; do
        install -m 0644 "$vertex_uav/$shader" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
    if [[ -r "$vertex_uav/vertex-input.vert.spv" ]]; then
        install -m 0644 "$vertex_uav/vertex-input.vert.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/vertex-input.vert.spv vertex-input.vert.spv 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ -n ${WINETONG_VK_VERTEX_REPLAY_SPIRV:-} ]]; then
        install -m 0644 "$WINETONG_VK_VERTEX_REPLAY_SPIRV" "$ramdisk/dxvk-uav.vert.spv"
        install -m 0644 "$vertex_uav/dxvk-uav.frag.spv" "$ramdisk/"
        cat >> "$ramdisk/files" <<'CPIO'
file /payload/run/winetong-d3d9/dxvk-uav.vert.spv dxvk-uav.vert.spv 0644 0 0
file /payload/run/winetong-d3d9/dxvk-uav.frag.spv dxvk-uav.frag.spv 0644 0 0
CPIO
    fi
fi
if [[ -n ${WINETONG_VK_TILE_LOGIC_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Tile logic requires a Venus ICD with shader tile image support}"
    tile_logic=$WINETONG_VK_TILE_LOGIC_DIR
    file -b "$tile_logic/venus-tile-logic" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$tile_logic/venus-tile-logic" "$ramdisk/"
    printf 'file /payload/run/winetong-d3d9/venus-tile-logic venus-tile-logic 0755 0 0\n' >> "$ramdisk/files"
    for shader in tile-logic.vert.spv tile-uint.frag.spv tile-unorm.frag.spv native-uint.frag.spv native-unorm.frag.spv; do
        install -m 0644 "$tile_logic/$shader" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
fi
level_11_1=${WINETONG_DXVK_D3D11_LEVEL_11_1:-0}
present_11_1=${WINETONG_DXVK_D3D11_1_PRESENT:-0}
if [[ ${WINETONG_VK_VERTEX_REPLAY:-0} == 1 ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Vertex replay requires the candidate Venus ICD}"
    touch "$ramdisk/vertex-replay"
    printf 'file /payload/run/winetong-d3d9/vertex-replay vertex-replay 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ ${WINETONG_VK_LOGIC_OP_TILE:-0} == 1 ]]; then
    test -n "${WINETONG_VK_TILE_LOGIC_DIR:?Logic operation regression requires the tile logic probes}"
    touch "$ramdisk/logic-op-tile"
    printf 'file /payload/run/winetong-d3d9/logic-op-tile logic-op-tile 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ $level_11_1 == 1 ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?D3D11.1 requires the upstream 2.6.2 release directory}"
    touch "$ramdisk/d3d11-level-11-1"
    printf 'file /payload/run/winetong-d3d9/d3d11-level-11-1 d3d11-level-11-1 0644 0 0\n' >> "$ramdisk/files"
fi
case "$present_11_1" in
1|inputs|indexed|restart|indirect|indirect-restart)
    [[ $level_11_1 == 1 && ${WINETONG_VK_VERTEX_REPLAY:-0} == 1 ]]
    touch "$ramdisk/d3d11-present-11-1"
    printf 'file /payload/run/winetong-d3d9/d3d11-present-11-1 d3d11-present-11-1 0644 0 0\n' >> "$ramdisk/files"
    if [[ $present_11_1 != 1 ]]; then
        present_variant=$present_11_1
        [[ $present_variant != inputs ]] || present_variant=input
        marker=d3d11-present-$present_variant
        touch "$ramdisk/$marker"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$marker" "$marker" >> "$ramdisk/files"
    elif [[ -n ${WINETONG_VK_VERTEX_REPLAY_BASELINE_ICD_DIR:-} ]]; then
        stage_venus_icd "$WINETONG_VK_VERTEX_REPLAY_BASELINE_ICD_DIR" venus-baseline
    fi
    ;;
esac
if [[ $viewport == 1 ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?D3D11 viewport requires the upstream 2.6.2 release directory}"
    touch "$ramdisk/d3d11-viewport"
    printf 'file /payload/run/winetong-d3d9/d3d11-viewport d3d11-viewport 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ $indirect == 1 ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?D3D11 indirect requires the upstream 2.6.2 release directory}"
    touch "$ramdisk/d3d11-indirect"
    printf 'file /payload/run/winetong-d3d9/d3d11-indirect d3d11-indirect 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ $present == 1 || $present == statistics-bench ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?D3D11 presentation requires the upstream 2.6.2 release directory}"
    touch "$ramdisk/d3d11-present"
    printf 'file /payload/run/winetong-d3d9/d3d11-present d3d11-present 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ $present == statistics-bench ]]; then
    stage_venus_icd "${WINETONG_VK_DXVK_STATISTICS_BASELINE_ICD_DIR:?D3D11 statistics benchmarking requires the baseline Venus ICD}" venus-baseline
    touch "$ramdisk/d3d11-present-statistics-bench"
    printf 'file /payload/run/winetong-d3d9/d3d11-present-statistics-bench d3d11-present-statistics-bench 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ $tessellation == 1 ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?D3D11 tessellation requires the upstream 2.6.2 release directory}"
    touch "$ramdisk/d3d11-tessellation"
    printf 'file /payload/run/winetong-d3d9/d3d11-tessellation d3d11-tessellation 0644 0 0\n' >> "$ramdisk/files"
    case "${WINETONG_VK_DXVK_STATISTICS:-0}" in
    0) ;;
    1|indirect|compat)
        marker=dxvk-statistics
        case "$WINETONG_VK_DXVK_STATISTICS" in
            indirect) marker=dxvk-statistics-indirect ;;
            compat) marker=dxvk-tessellation-compat ;;
        esac
        touch "$ramdisk/$marker"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$marker" "$marker" >> "$ramdisk/files"
        ;;
    *) printf 'WINETONG_VK_DXVK_STATISTICS expects 0, 1, indirect or compat\n' >&2; exit 2 ;;
    esac
fi
if [[ -n ${WINETONG_VK_MSAA_SECONDARY_DIR:-} ]]; then
    if [[ ! -f "$ramdisk/dxvk-tessellation-compat" && ${WINETONG_DXVK_MSAA_APPLICATION:-0} != 1 ]] ||
       [[ ! -f "$ramdisk/venus-trial.json" || ! -f "$ramdisk/lvp_icd.json" ]]; then
        printf 'MSAA secondary statistics requires the DXVK compat suite or MSAA application, and both ICDs\n' >&2
        exit 2
    fi
    if [[ ${WINETONG_VK_MSAA_SECONDARY_REPLAY:-0} == 1 ]]; then
        touch "$ramdisk/msaa-secondary-replay"
        printf 'file /payload/run/winetong-d3d9/msaa-secondary-replay msaa-secondary-replay 0644 0 0\n' >> "$ramdisk/files"
    fi
    msaa=$(realpath -e -- "$WINETONG_VK_MSAA_SECONDARY_DIR")
    if [[ ${WINETONG_VK_MSAA_SECONDARY_FULL:-0} == 1 ]]; then
        touch "$ramdisk/msaa-secondary-full"
        printf 'file /payload/run/winetong-d3d9/msaa-secondary-full msaa-secondary-full 0644 0 0\n' >> "$ramdisk/files"
        for name in venus-msaa-secondary-full.geom.spv venus-msaa-secondary-input.vert.spv \
                    venus-msaa-secondary-depth.frag.spv; do
            install -m 0644 "$msaa/$name" "$ramdisk/"
            printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
        done
    fi
    if [[ ${WINETONG_VK_MSAA_SECONDARY_INDIRECT:-0} == 1 ]]; then
        touch "$ramdisk/msaa-secondary-indirect"
        printf 'file /payload/run/winetong-d3d9/msaa-secondary-indirect msaa-secondary-indirect 0644 0 0\n' >> "$ramdisk/files"
        name=venus-msaa-secondary-indirect.comp.spv
        install -m 0644 "$msaa/$name" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_MSAA_SECONDARY_BLEND:-0} == 1 ]]; then
        touch "$ramdisk/msaa-secondary-blend"
        printf 'file /payload/run/winetong-d3d9/msaa-secondary-blend msaa-secondary-blend 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_MSAA_SECONDARY_FULL:-0} == 1 || ${WINETONG_VK_MSAA_SECONDARY_INDIRECT:-0} == 1 ||
          ${WINETONG_VK_MSAA_SECONDARY_BLEND:-0} == 1 ]]; then
        name=venus-msaa-secondary-full.vert.spv
        install -m 0644 "$msaa/$name" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    fi
    file -b "$msaa/venus-msaa-secondary-statistics" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$msaa/venus-msaa-secondary-statistics" "$ramdisk/"
    printf 'file /payload/run/winetong-d3d9/venus-msaa-secondary-statistics venus-msaa-secondary-statistics 0755 0 0\n' >> "$ramdisk/files"
    for stage in vert frag; do
        name=venus-msaa-secondary-statistics.$stage.spv
        install -m 0644 "$msaa/$name" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$name" "$name" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_VK_VARIABLE_PATCH_DIR:-} ]]; then
    if [[ ! -f "$ramdisk/dxvk-tessellation-compat" || ! -f "$ramdisk/venus-trial.json" || ! -f "$ramdisk/lvp_icd.json" ]]; then
        printf 'Variable tessellation patches require the DXVK compat suite and both ICDs\n' >&2
        exit 2
    fi
    variable_patch=$(realpath -e -- "$WINETONG_VK_VARIABLE_PATCH_DIR")
    file -b "$variable_patch/probe-amd64" | grep -Eq '^ELF 64-bit.*x86-64'
    mkdir -- "$ramdisk/variable-patch"
    install -m 0755 "$variable_patch/probe-amd64" "$ramdisk/variable-patch/probe"
    printf 'dir /payload/run/winetong-d3d9/variable-patch 0755 0 0\n' >> "$ramdisk/files"
    printf 'file /payload/run/winetong-d3d9/variable-patch/probe variable-patch/probe 0755 0 0\n' >> "$ramdisk/files"
    if [[ ${WINETONG_VK_VARIABLE_PATCH_PADDED:-0} == 1 ]]; then
        touch "$ramdisk/variable-patch/padded"
        printf 'file /payload/run/winetong-d3d9/variable-patch/padded variable-patch/padded 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_VARIABLE_PATCH_NATIVE:-0} == 1 ]]; then
        touch "$ramdisk/variable-patch/native"
        printf 'file /payload/run/winetong-d3d9/variable-patch/native variable-patch/native 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_VARIABLE_PATCH_DIVISORS:-0} == 1 ]]; then
        touch "$ramdisk/variable-patch/divisors"
        printf 'file /payload/run/winetong-d3d9/variable-patch/divisors variable-patch/divisors 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_VARIABLE_PATCH_NATIVE:-0} == 1 || ${WINETONG_VK_VARIABLE_PATCH_DIVISORS:-0} == 1 ]]; then
        for name in native-input.vert.spv native-capture.vert.spv native-input.comp.spv; do
            install -m 0644 "$variable_patch/$name" "$ramdisk/variable-patch/"
            printf 'file /payload/run/winetong-d3d9/variable-patch/%s variable-patch/%s 0644 0 0\n' \
                "$name" "$name" >> "$ramdisk/files"
        done
    fi
    for name in patch.vert.spv patch.tesc.spv patch.tese.spv patch.frag.spv raster.vert.spv \
                ubo-control.comp.spv ubo-evaluation.comp.spv domain.comp.spv input.comp.spv statistics.comp.spv; do
        install -m 0644 "$variable_patch/$name" "$ramdisk/variable-patch/"
        printf 'file /payload/run/winetong-d3d9/variable-patch/%s variable-patch/%s 0644 0 0\n' \
            "$name" "$name" >> "$ramdisk/files"
    done
fi
tess_control=${WINETONG_VK_TESS_CONTROL_STATISTICS:-0}
tess_clipping=${WINETONG_VK_TESS_CLIPPING_STATISTICS:-0}
if [[ -n ${WINETONG_VK_TESS_DOMAIN_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Tessellation domain tests require a Venus ICD}"
    domain=$(realpath -e -- "$WINETONG_VK_TESS_DOMAIN_DIR")
    file -b "$domain/venus-tessellation-domain" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$domain/venus-tessellation-domain" "$ramdisk/"
    printf 'file /payload/run/winetong-d3d9/venus-tessellation-domain venus-tessellation-domain 0755 0 0\n' >> "$ramdisk/files"
    for input in tessellation-domain.spv tessellation-domain.LICENSE tessellation-domain-reference.bin; do
        install -m 0644 "$domain/$input" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s %s 0644 0 0\n' "$input" "$input" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_VK_TESS_EXECUTION_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Tessellation PoCs require a Venus ICD}"
    execution=$(realpath -e -- "$WINETONG_VK_TESS_EXECUTION_DIR")
    if [[ ${WINETONG_VK_ORDERED_QUEUE:-0} == 1 ]]; then
        touch "$ramdisk/ordered-queue"
        printf 'file /payload/run/winetong-d3d9/ordered-queue ordered-queue 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_TESS_DRIVER:-0} == 1 ]]; then
        test -r "$execution/triangle/triangle-domain.bin"
        touch "$ramdisk/tessellation-driver"
        printf 'file /payload/run/winetong-d3d9/tessellation-driver tessellation-driver 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_TESS_QUERY_LIFECYCLE:-0} == 1 ]]; then
        test -r "$execution/triangle/triangle-domain.bin"
        touch "$ramdisk/tessellation-query-lifecycle"
        printf 'file /payload/run/winetong-d3d9/tessellation-query-lifecycle tessellation-query-lifecycle 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_TESS_COUNTED_DRAWS:-0} == 1 ]]; then
        test -r "$execution/triangle/dxvk.tesc.spv"
        touch "$ramdisk/tessellation-counted-draws"
        printf 'file /payload/run/winetong-d3d9/tessellation-counted-draws tessellation-counted-draws 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_VK_TESS_COUNTED_OCCLUSION:-0} == 1 ]]; then
        test -r "$execution/triangle/dxvk.tesc.spv"
        touch "$ramdisk/tessellation-counted-occlusion"
        printf 'file /payload/run/winetong-d3d9/tessellation-counted-occlusion tessellation-counted-occlusion 0644 0 0\n' >> "$ramdisk/files"
    fi
    file -b "$execution/venus-isoline-execution" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$execution/venus-isoline-execution" "$ramdisk/"
    printf 'file /payload/run/winetong-d3d9/venus-isoline-execution venus-isoline-execution 0755 0 0\n' >> "$ramdisk/files"
    if [[ -f "$execution/tessellation-input.comp.spv" ]]; then
        install -m 0644 "$execution/tessellation-input.comp.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/tessellation-input.comp.spv tessellation-input.comp.spv 0644 0 0\n' >> "$ramdisk/files"
    fi
    for shader in dxvk.vert dxvk.tesc dxvk.tese dxvk.frag tesc.comp tese.comp replay.vert instances.vert batches.comp; do
        install -m 0644 "$execution/$shader.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
    if [[ -f "$execution/dxvk.instance.vert.spv" ]]; then
        install -m 0644 "$execution/dxvk.instance.vert.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/dxvk.instance.vert.spv dxvk.instance.vert.spv 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ -d "$execution/triangle" ]]; then
        mkdir -- "$ramdisk/triangle"
        printf 'dir /payload/run/winetong-d3d9/triangle 0755 0 0\n' >> "$ramdisk/files"
        for input in dxvk.vert.spv dxvk.tesc.spv dxvk.tese.spv dxvk.frag.spv tesc.comp.spv tese.comp.spv triangle-domain.bin; do
            install -m 0644 "$execution/triangle/$input" "$ramdisk/triangle/"
            printf 'file /payload/run/winetong-d3d9/triangle/%s triangle/%s 0644 0 0\n' "$input" "$input" >> "$ramdisk/files"
        done
        if [[ ${WINETONG_VK_ORDINARY_COUNTED_OCCLUSION:-0} == 1 ]]; then
            for input in ia-stats-draw-index.vert.spv ia-stats.frag.spv; do
                install -m 0644 "$execution/triangle/$input" "$ramdisk/triangle/"
                printf 'file /payload/run/winetong-d3d9/triangle/%s triangle/%s 0644 0 0\n' "$input" "$input" >> "$ramdisk/files"
            done
            touch "$ramdisk/ordinary-counted-occlusion"
            printf 'file /payload/run/winetong-d3d9/ordinary-counted-occlusion ordinary-counted-occlusion 0644 0 0\n' >> "$ramdisk/files"
        fi
        if [[ -f "$execution/triangle/dxvk.tese.xfb.spv" ]]; then
            install -m 0644 "$execution/triangle/dxvk.tese.xfb.spv" "$ramdisk/triangle/"
            printf 'file /payload/run/winetong-d3d9/triangle/dxvk.tese.xfb.spv triangle/dxvk.tese.xfb.spv 0644 0 0\n' >> "$ramdisk/files"
        fi
    fi
    if [[ -d "$execution/resources" ]]; then
        mkdir -- "$ramdisk/tess-resources"
        printf 'dir /payload/run/winetong-d3d9/tess-resources 0755 0 0\n' >> "$ramdisk/files"
        for shader in dxvk.tesc dxvk.tese tesc.comp tese.comp; do
            install -m 0644 "$execution/resources/$shader.spv" "$ramdisk/tess-resources/"
            printf 'file /payload/run/winetong-d3d9/tess-resources/%s.spv tess-resources/%s.spv 0644 0 0\n' \
                "$shader" "$shader" >> "$ramdisk/files"
        done
    fi
fi
if [[ -n ${WINETONG_VK_TESS_STAGE_STATISTICS_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Tessellation statistics require a candidate Venus ICD}"
    stage_counts=$WINETONG_VK_TESS_STAGE_STATISTICS_DIR
    probe=venus-tessellation-statistics
    file -b "$stage_counts/$probe" | grep -Eq '^ELF 64-bit.*x86-64'
    mkdir -- "$ramdisk/tess-stage"
    install -m 0755 "$stage_counts/$probe" "$ramdisk/tess-stage/"
    printf 'dir /payload/run/winetong-d3d9/tess-stage 0755 0 0\n' >> "$ramdisk/files"
    printf 'file /payload/run/winetong-d3d9/tess-stage/%s tess-stage/%s 0755 0 0\n' "$probe" "$probe" >> "$ramdisk/files"
    shaders=(vert)
    for domain in triangles quads lines; do
        shaders+=("$domain".{tesc,capture.tese,points.tese,plain.tese,geom})
    done
    for shader in "${shaders[@]}"; do
        install -m 0644 "$stage_counts/$shader.spv" "$ramdisk/tess-stage/"
        printf 'file /payload/run/winetong-d3d9/tess-stage/%s.spv tess-stage/%s.spv 0644 0 0\n' \
            "$shader" "$shader" >> "$ramdisk/files"
    done
fi
if [[ $tess_control == 1 || $tess_clipping == 1 ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?Tessellation statistics require a candidate Venus ICD}"
    test -n "${WINETONG_VK_TESSELLATION_DIR:?Tessellation statistics require the Vulkan probe directory}"
fi
if [[ $tess_control == 1 ]]; then
    touch "$ramdisk/tess-control-statistics"
    printf 'file /payload/run/winetong-d3d9/tess-control-statistics tess-control-statistics 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ $tess_clipping == 1 ]]; then
    touch "$ramdisk/tess-clipping-statistics"
    printf 'file /payload/run/winetong-d3d9/tess-clipping-statistics tess-clipping-statistics 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ $tessellation == 1 || $tess_control == 1 || $tess_clipping == 1 ]]; then
    if [[ -n ${WINETONG_VK_TESSELLATION_DIR:-} ]]; then
        tess_spv=$WINETONG_VK_TESSELLATION_DIR
        file -b "$tess_spv/venus-tessellation" | grep -q 'ELF 64-bit.*x86-64'
        install -m 0755 "$tess_spv/venus-tessellation" "$ramdisk/venus-tessellation"
        printf 'file /payload/run/winetong-d3d9/venus-tessellation venus-tessellation 0755 0 0\n' >> "$ramdisk/files"
        for stage in vert tesc tese frag; do
            install -m 0644 "$tess_spv/tess.$stage.spv" "$ramdisk/"
            printf 'file /payload/run/winetong-d3d9/tess.%s.spv tess.%s.spv 0644 0 0\n' "$stage" "$stage" >> "$ramdisk/files"
        done
        if [[ -f $tess_spv/tess-duplicate.tesc.spv ]]; then
            install -m 0644 "$tess_spv/tess-duplicate.tesc.spv" "$ramdisk/"
            printf 'file /payload/run/winetong-d3d9/tess-duplicate.tesc.spv tess-duplicate.tesc.spv 0644 0 0\n' >> "$ramdisk/files"
        fi
        if [[ -f $tess_spv/dxvk.vert.spv ]]; then
            for shader in dxvk.vert dxvk.tesc dxvk.tese dxvk.frag; do
                install -m 0644 "$tess_spv/$shader.spv" "$ramdisk/"
                printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
            done
            for shader in dxvk-domain-tes.tesc dxvk-constant.tese dxvk-coords.tese dxvk-optimized-tes.tese dxvk-optimized-tcs.tesc; do
                if [[ ! -f $tess_spv/$shader.spv ]]; then continue; fi
                install -m 0644 "$tess_spv/$shader.spv" "$ramdisk/"
                printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
            done
        fi
    fi
fi
if [[ -n ${WINETONG_DXVK_XFB_RASTER_REFERENCE:-} ]]; then
    test -z "$reference_dir"
    test "${WINETONG_DXVK_XFB_MULTISTREAM:-0}" = 0
    reference_dir=$WINETONG_DXVK_XFB_RASTER_REFERENCE
    reference_version=3.1.1
    touch "$ramdisk/d3d11-multistream-raster"
    printf 'file /payload/run/winetong-d3d9/d3d11-multistream-raster d3d11-multistream-raster 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ -n $reference_dir ]]; then
    test -z "$stream_dll_dir"
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?The DXVK reference requires a Venus candidate ICD}"
    stream_dll_dir=$(realpath -e -- "$reference_dir")
    (cd "$stream_dll_dir" && sha256sum -c "$tests/../graphics/dxvk/release-$reference_version.sha256")
    touch "$ramdisk/d3d10-reference"
    printf 'file /payload/run/winetong-d3d9/d3d10-reference d3d10-reference 0644 0 0\n' >> "$ramdisk/files"
    if [[ ${WINETONG_DXVK_XFB_POSITION:-0} == 1 ]]; then
        touch "$ramdisk/xfb-position"
        printf 'file /payload/run/winetong-d3d9/xfb-position xfb-position 0644 0 0\n' >> "$ramdisk/files"
    fi
elif [[ -n $stream_dll_dir ]]; then
    test -n "${WINETONG_D3D9_DXVK_CANDIDATE:?Stream diagnostics require the DXVK candidate matrix}"
    test -n "${WINETONG_D3D9_LVP_ROOT:?Stream diagnostics require the lavapipe control}"
fi
if [[ ${WINETONG_DXVK_MSAA_APPLICATION:-0} == 1 ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?MSAA application coverage requires the upstream DXVK 2.6.2 release directory}"
    touch "$ramdisk/d3d-msaa-query"
    printf 'file /payload/run/winetong-d3d9/d3d-msaa-query d3d-msaa-query 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ ${WINETONG_DXVK_MSAA_QUERY_TRACE:-0} == 1 ]]; then
    [[ -f $ramdisk/d3d-msaa-query && -f $ramdisk/lvp_icd.json ]] ||
        { printf 'MSAA query tracing requires the MSAA application and lavapipe control.\n' >&2; exit 1; }
fi
if [[ ${WINETONG_DXVK_MSAA_PIXEL_CONTROLS:-0} == 1 ]]; then
    test -f "$ramdisk/d3d-msaa-query"
    touch "$ramdisk/d3d-msaa-pixel-controls"
    printf 'file /payload/run/winetong-d3d9/d3d-msaa-pixel-controls d3d-msaa-pixel-controls 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ -n $stream_dll_dir ]]; then
    for bits in 64 32; do
        cc=${WINETONG_PE64_CC:-x86_64-w64-mingw32-clang}
        arch='PE32\+.*DLL.*x86-64'
        if [[ $bits == 32 ]]; then
            cc=${WINETONG_PE32_CC:-i686-w64-mingw32-clang}
            arch='PE32 .*DLL.*Intel 80386'
        fi
        exe=stream$bits.exe
        "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/$exe" \
            "$tests/d3d11-stream-probe.c" -ld3d11 -ld3dcompiler
        "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/blend-order$bits.exe" \
            "$tests/d3d11-blend-order-probe.c" -ld3d11 -ld3dcompiler
        printf 'dir /payload/run/winetong-d3d9/stream%s 0755 0 0\n' "$bits" >> "$ramdisk/files"
        printf 'file /payload/run/winetong-d3d9/stream%s/stream.exe %s 0644 0 0\n' "$bits" "$exe" >> "$ramdisk/files"
        printf 'file /payload/run/winetong-d3d9/stream%s/blend-order.exe blend-order%s.exe 0644 0 0\n' \
            "$bits" "$bits" >> "$ramdisk/files"
        if [[ ${WINETONG_DXVK_MSAA_APPLICATION:-0} == 1 ]]; then
            "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/msaa-query$bits.exe" \
                "$tests/d3d-msaa-query-probe.c" -ld3d11 -ld3dcompiler -ldxguid
            printf 'file /payload/run/winetong-d3d9/stream%s/msaa-query.exe msaa-query%s.exe 0644 0 0\n' \
                "$bits" "$bits" >> "$ramdisk/files"
        fi
        if [[ $indirect == 1 ]]; then
            "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/indirect$bits.exe" \
                "$tests/d3d11-indirect-probe.c" -ld3d11 -ld3dcompiler
            printf 'file /payload/run/winetong-d3d9/stream%s/indirect.exe indirect%s.exe 0644 0 0\n' \
                "$bits" "$bits" >> "$ramdisk/files"
        fi
        if [[ $present == statistics-bench || ( $present == 1 || -e $ramdisk/d3d11-present-11-1 ) && $bits == 64 ]]; then
            "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/present$bits.exe" \
                "$tests/d3d11-present-probe.c" -ld3d11 -ld3dcompiler -luuid -luser32
            printf 'file /payload/run/winetong-d3d9/stream%s/present.exe present%s.exe 0644 0 0\n' "$bits" "$bits" >> "$ramdisk/files"
        fi
        if [[ $tessellation == 1 ]]; then
            "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/tessellation$bits.exe" \
                "$tests/d3d11-tessellation-probe.c" -ld3d11 -ld3dcompiler
            printf 'file /payload/run/winetong-d3d9/stream%s/tessellation.exe tessellation%s.exe 0644 0 0\n' \
                "$bits" "$bits" >> "$ramdisk/files"
        fi
        if [[ $viewport == 1 ]]; then
            "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/viewport$bits.exe" \
                "$tests/d3d11-viewport-probe.c" -ld3d11
            printf 'file /payload/run/winetong-d3d9/stream%s/viewport.exe viewport%s.exe 0644 0 0\n' \
                "$bits" "$bits" >> "$ramdisk/files"
        fi
        if [[ $level_11_1 == 1 ]]; then
            "$cc" -O2 -s -std=c11 -Wall -Wextra -Werror -o "$ramdisk/level-11-1-$bits.exe" \
                "$tests/d3d11-level-11-1-probe.c" -ld3d11 -luuid
            printf 'file /payload/run/winetong-d3d9/stream%s/level-11-1.exe level-11-1-%s.exe 0644 0 0\n' \
                "$bits" "$bits" >> "$ramdisk/files"
        fi
        for name in d3d10core.dll d3d11.dll dxgi.dll; do
            dll=$stream_dll_dir/x$bits/$name
            file -b "$dll" | grep -Eq "$arch"
            install -m 0644 "$dll" "$ramdisk/$bits-$name"
            printf 'file /payload/run/winetong-d3d9/stream%s/%s %s-%s 0644 0 0\n' \
                "$bits" "$name" "$bits" "$name" >> "$ramdisk/files"
        done
    done
fi
if [[ ${WINETONG_DXVK_XFB_MULTISTREAM:-0} == 1 ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?D3D11 multistream requires the upstream DXVK release directory}"
    touch "$ramdisk/d3d11-multistream"
    printf 'file /payload/run/winetong-d3d9/d3d11-multistream d3d11-multistream 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ ${WINETONG_DXVK_XFB_INDIRECT:-0} == 1 ]]; then
    test -n "${WINETONG_DXVK_D3D10_REFERENCE:?Indirect multistream requires the upstream DXVK release directory}"
    touch "$ramdisk/d3d11-multistream-indirect"
    printf 'file /payload/run/winetong-d3d9/d3d11-multistream-indirect d3d11-multistream-indirect 0644 0 0\n' >> "$ramdisk/files"
    if [[ ${WINETONG_DXVK_XFB_COMPLETION_EVENT:-0} == 1 ]]; then
        touch "$ramdisk/xfb-completion-event"
        printf 'file /payload/run/winetong-d3d9/xfb-completion-event xfb-completion-event 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_DXVK_XFB_ISOLATED:-0} == 1 || ${WINETONG_DXVK_XFB_ISOLATED:-0} == sequence ]]; then
        touch "$ramdisk/xfb-isolated-cases"
        printf 'file /payload/run/winetong-d3d9/xfb-isolated-cases xfb-isolated-cases 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_DXVK_XFB_ISOLATED:-0} == sequence ]]; then
        touch "$ramdisk/xfb-draw-sequences"
        printf 'file /payload/run/winetong-d3d9/xfb-draw-sequences xfb-draw-sequences 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_DXVK_XFB_ISOLATED:-0} == submission ]]; then
        touch "$ramdisk/xfb-submission"
        printf 'file /payload/run/winetong-d3d9/xfb-submission xfb-submission 0644 0 0\n' >> "$ramdisk/files"
    fi
    if [[ ${WINETONG_DXVK_XFB_ISOLATED:-0} == layout ]]; then
        stage_venus_icd "${WINETONG_DXVK_XFB_LAYOUT_BASELINE_ICD_DIR:?XFB layout A/B requires the baseline Venus ICD}" venus-baseline
        test -n "${WINETONG_VK_XFB_SEQUENCE_DIR:?XFB layout A/B requires the Vulkan sequence probe}"
        touch "$ramdisk/xfb-layout"
        printf 'file /payload/run/winetong-d3d9/xfb-layout xfb-layout 0644 0 0\n' >> "$ramdisk/files"
    fi
fi
if [[ -n ${WINETONG_VK_XFB_SEQUENCE_DIR:-} ]]; then
    test -n "${WINETONG_TEST_VENUS_ICD_DIR:?The XFB sequence requires the candidate Venus ICD}"
    sequence=$WINETONG_VK_XFB_SEQUENCE_DIR
    file -b "$sequence/venus-stream-shaders" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$sequence/venus-stream-shaders" "$ramdisk/venus-xfb-sequence"
    printf 'file /payload/run/winetong-d3d9/venus-xfb-sequence venus-xfb-sequence 0755 0 0\n' >> "$ramdisk/files"
    sequence_shaders=(xfb-sequence.vert xfb-sequence-args.comp)
    if [[ -f "$sequence/xfb-sequence-raster.geom.spv" ]]; then
        sequence_shaders+=(xfb-sequence-raster.geom xfb-sequence-raster.frag)
    else
        sequence_shaders+=(xfb-sequence.geom xfb-sequence-native.geom)
    fi
    for shader in "${sequence_shaders[@]}"; do
        install -m 0644 "$sequence/$shader.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_VK_XFB_REPLAY_DIR:-} ]]; then
    replay=$WINETONG_VK_XFB_REPLAY_DIR
    file -b "$replay/venus-stream-shaders" | grep -Eq '^ELF 64-bit.*x86-64'
    install -m 0755 "$replay/venus-stream-shaders" "$ramdisk/venus-xfb-replay"
    printf 'file /payload/run/winetong-d3d9/venus-xfb-replay venus-xfb-replay 0755 0 0\n' >> "$ramdisk/files"
    shaders=(xfb-replay.vert xfb-replay-args.comp xfb-replay.frag)
    if [[ -f $replay/xfb-replay-source.geom.spv ]]; then
        shaders+=(xfb-replay-source.geom xfb-replay-scatter.comp)
    else
        shaders+=(xfb-replay-0.geom xfb-replay-1.geom)
        if [[ -f $replay/xfb-replay-scatter.comp.spv ]]; then shaders+=(xfb-replay-scatter.comp); fi
    fi
    for shader in "${shaders[@]}"; do
        install -m 0644 "$replay/$shader.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_VK_MULTISTREAM_DIR:-} ]]; then
    stream=$WINETONG_VK_MULTISTREAM_DIR
    file -b "$stream/venus-multistream" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$stream/venus-multistream" "$ramdisk/venus-multistream"
    printf 'file /payload/run/winetong-d3d9/venus-multistream venus-multistream 0755 0 0\n' >> "$ramdisk/files"
    if [[ ${WINETONG_VK_XFB_ATTACHMENTS:-0} == 1 ]]; then
        touch "$ramdisk/xfb-attachments"
        printf 'file /payload/run/winetong-d3d9/xfb-attachments xfb-attachments 0644 0 0\n' >> "$ramdisk/files"
    fi
    shaders=(xfb-multistream.vert xfb-multistream.geom xfb-scatter)
    if [[ -f "$stream/xfb-multistream-triangles.geom.spv" ]]; then
        shaders+=(xfb-multistream-triangles.geom)
    fi
    if [[ ${WINETONG_VK_XFB_ATTACHMENTS:-0} == 1 && -f "$stream/xfb-multistream.frag.spv" ]]; then
        shaders+=(xfb-multistream.frag xfb-multistream-raster.geom)
        if [[ -f "$stream/xfb-multistream-triangles.geom.spv" ]]; then
            shaders+=(xfb-multistream-raster-triangles.geom)
        fi
    fi
    if [[ -n ${WINETONG_TEST_VENUS_ICD_DIR:-} ]]; then
        shaders+=(xfb-multistream-native.vert)
    fi
    for shader in "${shaders[@]}"; do
        install -m 0644 "$stream/$shader.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
fi
if [[ -n ${WINETONG_VK_STREAM_RECORDS_DIR:-} ]]; then
    if [[ ! -f "$ramdisk/dxvk-tessellation-compat" || ! -f "$ramdisk/venus-trial.json" || ! -f "$ramdisk/lvp_icd.json" ]]; then
        printf 'Stream output records require the DXVK compat suite and both ICDs\n' >&2
        exit 2
    fi
    records=$WINETONG_VK_STREAM_RECORDS_DIR
    file -b "$records/records" | grep -Eq '^ELF 64-bit.*x86-64'
    mkdir -p -- "$ramdisk/stream-records"
    install -m 0755 "$records/records" "$ramdisk/stream-records/"
    cat >> "$ramdisk/files" <<'CPIO'
dir /payload/run/winetong-d3d9/stream-records 0755 0 0
file /payload/run/winetong-d3d9/stream-records/records stream-records/records 0755 0 0
CPIO
    for shader in records.vert dxvk.vert dxvk.tesc dxvk.tese separate-native.geom separate-tess.geom packed-native.geom packed-tess.geom; do
        install -m 0644 "$records/$shader.spv" "$ramdisk/stream-records/"
        printf 'file /payload/run/winetong-d3d9/stream-records/%s.spv stream-records/%s.spv 0644 0 0\n' \
            "$shader" "$shader" >> "$ramdisk/files"
    done
fi
if [[ ${WINETONG_DXVK_STREAM_DUMP:-0} == 1 ]]; then
    if [[ ! -x "$ramdisk/stream-records/records" ]]; then
        printf 'Stock DXVK stream shader capture requires the stream records probe\n' >&2
        exit 2
    fi
    touch "$ramdisk/dxvk-stream-dump"
    printf 'file /payload/run/winetong-d3d9/dxvk-stream-dump dxvk-stream-dump 0644 0 0\n' >> "$ramdisk/files"
fi
if [[ -n ${WINETONG_VK_STREAM_DIR:-} ]]; then
    stream=$WINETONG_VK_STREAM_DIR
    file -b "$stream/venus-stream-shaders" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$stream/venus-stream-shaders" "$ramdisk/venus-stream-shaders"
    install -m 0644 "$stream/vertex.spv" "$stream/geometry.spv" "$stream/reference.spv" "$ramdisk/"
    cat >> "$ramdisk/files" <<'CPIO'
file /payload/run/winetong-d3d9/venus-stream-shaders venus-stream-shaders 0755 0 0
file /payload/run/winetong-d3d9/vertex.spv vertex.spv 0644 0 0
file /payload/run/winetong-d3d9/geometry.spv geometry.spv 0644 0 0
file /payload/run/winetong-d3d9/reference.spv reference.spv 0644 0 0
CPIO
    for shader in geometry-stream-zero geometry-lowered geometry-linked-stream-zero; do
        if [[ ! -f "$stream/$shader.spv" ]]; then continue; fi
        install -m 0644 "$stream/$shader.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
    if [[ -f "$stream/geometry-linked.spv" ]]; then
        for shader in geometry-linked vertex-alt geometry-alt-linked; do
            install -m 0644 "$stream/$shader.spv" "$ramdisk/"
            printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
        done
    fi
fi
if [[ -n ${WINETONG_VK_BLEND_DIR:-} ]]; then
    blend=$WINETONG_VK_BLEND_DIR
    file -b "$blend/venus-blend-attachments" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$blend/venus-blend-attachments" "$ramdisk/venus-blend-attachments"
    printf 'file /payload/run/winetong-d3d9/venus-blend-attachments venus-blend-attachments 0755 0 0\n' \
        >> "$ramdisk/files"
    for shader in venus-blend-attachments.vert venus-blend-native.frag venus-blend-mrt.frag; do
        install -m 0644 "$blend/$shader.spv" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
    done
    if [[ -f "$blend/blend-writeback-split.spv" ]]; then
        file -b "$blend/venus-blend-writeback" | grep -q 'ELF 64-bit.*x86-64'
        install -m 0755 "$blend/venus-blend-writeback" "$ramdisk/"
        printf 'file /payload/run/winetong-d3d9/venus-blend-writeback venus-blend-writeback 0755 0 0\n' >> "$ramdisk/files"
        for shader in venus-blend-fullscreen.vert blend-writeback-native blend-writeback-split \
                      blend-follow blend-observe blend-seed blend-merge blend-client; do
            install -m 0644 "$blend/$shader.spv" "$ramdisk/"
            printf 'file /payload/run/winetong-d3d9/%s.spv %s.spv 0644 0 0\n' "$shader" "$shader" >> "$ramdisk/files"
        done
    fi
fi
if [[ -n ${WINETONG_D3D9_STRACE:-} ]]; then
    file -b "$WINETONG_D3D9_STRACE" | grep -q 'ELF 64-bit.*x86-64'
    install -m 0755 "$WINETONG_D3D9_STRACE" "$ramdisk/strace"
    install -m 0644 "$tests/d3d9-fault-module.awk" "$ramdisk/fault-module.awk"
    cat >> "$ramdisk/files" <<'CPIO'
file /payload/run/winetong-d3d9/strace strace 0755 0 0
file /payload/run/winetong-d3d9/fault-module.awk fault-module.awk 0644 0 0
CPIO
fi
sed -i "/printf '%s\\\\n' 'WINETONG_READY'/a\\        /run/winetong-d3d9/run \&" "$ramdisk/wine-session"
grep -Fq '/run/winetong-d3d9/run &' "$ramdisk/wine-session"
if [[ ${WINETONG_VK_COUNTED_FOCUS:-0} == 1 ]]; then
    test -r "$ramdisk/ia-counted-instance-batches"
    test -r "$ramdisk/tessellation-counted-occlusion"
    touch "$ramdisk/counted-focus"
    printf 'file /payload/run/winetong-d3d9/counted-focus counted-focus 0644 0 0\n' >> "$ramdisk/files"
fi
(cd "$ramdisk" && "$cpio" -t 0 files) | gzip -n > "$out/winetong-initramfs.cpio.gz"
(cd "$out" && sha256sum winetong-initramfs.cpio.gz winetong-ubuntu-amd64.img.gz > SHA256SUMS)
