#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
fixture=/run/winetong-tropics-fixture
if ! mode=$(cat "$fixture/mode"); then
    printf '%s\n' 'WINETONG_TROPICS_DONE failures=1'
    exit 1
fi
staging=.wt-tropics-test
socket=/run/winetong/tropics-test.sock
game="${WINEPREFIX:?}/drive_c/$staging"
if [ -x "$fixture/rgba4-probe" ]; then
    VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json VN_DEBUG=d3d9_trial,bcn_decode "$fixture/rgba4-probe" ||
        printf 'WINETONG_RGBA4_PROBE_FAILED status=%s\n' "$?"
fi
if [ -x "$fixture/rgba4-sample" ]; then
    status=0
    VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json VN_DEBUG=d3d9_trial,bcn_decode \
        "$fixture/rgba4-sample" native "$fixture/rgba4-sample.spv" || status=$?
    printf 'WINETONG_RGBA4_INTEGRATED status=%s\n' "$status"
fi
mkdir -p "$game"
cp -r "$fixture/app/." "$game/"
if [ "$mode" = trace-pipeline ]; then
    mkdir -p "$game/spirv"
    export DXVK_SHADER_DUMP_PATH="C:\\$staging\\spirv"
    export MESA_LOG_LEVEL=debug
fi
if [ "$mode" = swapchain ] && [ -f "$game/stream32.exe" ]; then
    export WINETONG_XFB_COMPLETION_EVENT=1
fi
service=
trap 'if [ -n "$service" ]; then kill "$service" 2>/dev/null || :; fi; rm -r -- "$game"; rm -f -- "$socket"' EXIT
start_service() {
    /usr/local/libexec/winetong_ctl --listen-unix "$socket" "$@" &
    service=$!
    for i in 1 2 3 4 5; do
        [ ! -S "$socket" ] || break
        sleep 1
    done
    test -S "$socket"
}

run_msaa_case() (
    bits=$1 api=$2
    case "$api" in
        10.1) probe_mode=10.1-msaa-statistics; scenes='strict without-depth without-stencil' ;;
        11.0) probe_mode=11-msaa-statistics; scenes='strict without-depth without-stencil read-only' ;;
    esac
    offset=$(wc -c < "$msaa_log")
    log="$game/msaa-case.log"
    status=0
    printf 'WINETONG_PRODUCT_MSAA_CASE api=%s bits=%s id=%s\n' "$api" "$bits" "$id"
    "$fixture/launch" "$id" 3 "$staging" "$staging/msaa-query$bits.exe" "$probe_mode" || status=$?
    tail -c "+$((offset + 1))" "$msaa_log" | tr -d '\r' > "$log"
    grep -E '^info: +(DXVK: v|Device : )|^WINETONG_D3D_MSAA_(DEVICE|ERROR) ' "$log" || :
    grep -Eq '^info: +DXVK: v2\.6\.2$' "$log" &&
        grep -Eq '^info: +Device : Virtio-GPU Venus( |$)' "$log" || status=1
    for scene in $scenes; do
        sleep 0.2
        grep -E "^WINETONG_D3D_MSAA_(QUERY|PIXELS|PIXEL_ERROR) case=$scene " "$log" || :
        grep -Eq "^WINETONG_D3D_MSAA_QUERY case=$scene size=88 hr=00000000 .* match=1$" "$log" &&
            grep -Fxq "WINETONG_D3D_MSAA_PIXELS case=$scene target=0 matched=128 total=128" "$log" &&
            grep -Fxq "WINETONG_D3D_MSAA_PIXELS case=$scene target=1 matched=128 total=128" "$log" || status=1
    done
    cases=3
    if [ "$api" = 11.0 ]; then cases=4; fi
    sleep 0.2
    grep '^WINETONG_D3D_MSAA_RESULT ' "$log" || :
    grep -Fxq "WINETONG_D3D_MSAA_RESULT bits=$bits api=$api samples=4 targets=2 depth_stencil=d24s8 cases=$cases passed=$cases match=1 statistics=1" "$log" || status=1
    printf 'WINETONG_PRODUCT_MSAA_DONE api=%s bits=%s status=%s\n' "$api" "$bits" "$status"
    return "$status"
)

id=8200
failures=0
if [ "$mode" = swapchain ] && { [ -f "$game/msaa-query32.exe" ] || [ -f "$game/msaa-query64.exe" ]; }; then
    # Capture individual process logs without changing the renderer or losing
    # the live output of the other product launch cases.
    msaa_log="$game/msaa-ctl.log"
    if [ -x "$fixture/msaa-wine" ]; then
        printf '%s\n' 'WINETONG_PRODUCT_MSAA_PROFILE mode=trial'
        start_service --wine "$fixture/msaa-wine" > "$msaa_log" 2>&1
    else
        printf '%s\n' 'WINETONG_PRODUCT_MSAA_PROFILE mode=default'
        start_service > "$msaa_log" 2>&1
    fi
    for bits in 32 64; do
        for api in 10.1 11.0; do
            id=$((id + 1))
            run_msaa_case "$bits" "$api" || failures=$((failures + 1))
        done
    done
    kill "$service" 2>/dev/null || :
    wait "$service" 2>/dev/null || :
    rm -f -- "$socket"
    service=
fi
start_service
if [ "$mode" = swapchain ]; then
    for bits in 32 64; do
        if [ -f "$game/query-abi$bits.exe" ]; then
            id=$((id + 1))
            status=0
            printf 'WINETONG_PRODUCT_QUERY_ABI_CASE bits=%s\n' "$bits"
            "$fixture/launch" "$id" 3 "$staging" "$staging/query-abi$bits.exe" --dxvk-2.6.2 || status=$?
            printf 'WINETONG_PRODUCT_QUERY_ABI_DONE bits=%s status=%s\n' "$bits" "$status"
            if [ "$status" -ne 0 ]; then
                failures=$((failures + 1))
            fi
        fi
        if [ -f "$game/stream$bits.exe" ]; then
            id=$((id + 1))
            status=0
            printf 'WINETONG_PRODUCT_XFB_CASE bits=%s\n' "$bits"
            "$fixture/launch" "$id" 3 "$staging" "$staging/stream$bits.exe" 11-multistream-indirect || status=$?
            printf 'WINETONG_PRODUCT_XFB_DONE bits=%s status=%s\n' "$bits" "$status"
            if [ "$status" -ne 0 ]; then
                failures=$((failures + 1))
            fi
        fi
        for api in d3d9 d3d10.0 d3d10.1 d3d11.0; do
            id=$((id + 1))
            status=0
            printf 'WINETONG_SWAPCHAIN_CASE api=%s bits=%s\n' "$api" "$bits"
            "$fixture/launch" "$id" 3 "$staging" "$staging/swapchain$bits.exe" "$api" || status=$?
            printf 'WINETONG_SWAPCHAIN_CASE_DONE api=%s bits=%s status=%s\n' "$api" "$bits" "$status"
            if [ "$status" -ne 0 ]; then
                failures=$((failures + 1))
            fi
        done
    done
    printf 'WINETONG_SWAPCHAIN_DONE failures=%s\n' "$failures"
    exit "$((failures != 0))"
fi
for bits in 32 64; do
    exe=d3d9-probe$bits.exe
    if [ -f "$game/$exe" ]; then
        id=$((id + 1))
        status=0
        "$fixture/launch" "$id" 3 "$staging" "$staging/$exe" rgba4-stretch || status=$?
        printf 'WINETONG_TROPICS_D3D9_STRETCH bits=%s status=%s\n' "$bits" "$status"
        if [ "$status" -ne 0 ]; then
            failures=$((failures + 1))
        fi
    fi
done
sample_times='45 60 75'
defines=RELEASE
close_attempts=5
if [ "${mode%-reopen}" != "$mode" ]; then
    sample_times='90 120'
    defines=PHORONIX
    close_attempts=15
elif [ "$mode" = trace-pipeline ] || [ "${mode#direct3d}" != "$mode" ]; then
    sample_times='90 120 150'
    defines=PHORONIX
elif [ "$mode" = compare-backends ]; then
    sample_times='90 120 150 180'
    defines=PHORONIX
fi
run_case() {
    backend=$1
    fullscreen=$2
    renderer=$3
    label=${4:-$backend-$fullscreen}
    id=$((id + 1))
    printf 'WINETONG_TROPICS_START case=%s id=%s fullscreen=%s\n' "$label" "$id" "$fullscreen"
    "$fixture/launch" "$id" "$renderer" "$staging" "$staging/Tropics.exe" \
        -video_app "$backend" -sound_app null -video_fullscreen "$fullscreen" -video_mode -1 \
        -video_width 1024 -video_height 768 -data_path ./ -engine_config data/unigine.cfg \
        -system_script tropics/unigine.cpp -extern_define "$defines" &
    runner=$!
    last=0
    status=0
    for seconds in $sample_times; do
        sleep "$((seconds - last))"
        if ! kill -0 "$runner" 2>/dev/null; then
            status=1
            break
        fi
        printf 'WINETONG_TROPICS_CAPTURE case=%s seconds=%s\n' "$label" "$seconds"
        last=$seconds
    done
    if kill -0 "$runner" 2>/dev/null; then
        close_status=0
        wine taskkill /IM Tropics.exe >/dev/null 2>&1 || close_status=$?
        printf 'WINETONG_TROPICS_CLOSE case=%s status=%s\n' "$label" "$close_status"
        attempt=0
        while [ "$attempt" -lt "$close_attempts" ] && kill -0 "$runner" 2>/dev/null; do
            sleep 3
            attempt=$((attempt + 1))
        done
        if kill -0 "$runner" 2>/dev/null; then
            printf 'WINETONG_TROPICS_FORCE_CLOSE case=%s\n' "$label"
            wine taskkill /F /IM Tropics.exe >/dev/null 2>&1 || :
            status=1
        fi
    fi
    wait "$runner" || status=1
    printf 'WINETONG_TROPICS_CASE_DONE case=%s status=%d\n' "$label" "$status"
    if [ "$status" -ne 0 ]; then
        failures=$((failures + 1))
    fi
    sleep 1
}
if [ "$mode" = trace-pipeline ]; then
    run_case direct3d11 0 3 direct3d11-dxvk
    for shader in VS_e8236967b48b219d8268e95816133de42989723e FS_8b016028a7e83b8f02a6faf037211c54c467a716; do
        path="$game/spirv/$shader.spv"
        if [ -f "$path" ]; then
            sha256sum "$path"
            base64 -w 384 "$path" | while IFS= read -r part; do
                printf 'WINETONG_TROPICS_SPIRV %s %s\n' "$shader" "$part"
                # Let the guest console drain before sending the next record.
                sleep 0.1
            done
        fi
    done
elif [ "$mode" = compare-backends ]; then
    run_case direct3d11 0 3 direct3d11-dxvk
    run_case direct3d11 0 1 direct3d11-wined3d
elif [ "${mode%-reopen}" != "$mode" ]; then
    if [ "$mode" = default-reopen ]; then
        set -- direct3d9 direct3d10 direct3d11
    else
        set -- "${mode%-reopen}"
    fi
    for api do
        run_case "$api" 1 3
        run_case "$api" 0 3
    done
elif [ "${mode#direct3d}" != "$mode" ]; then
    run_case "$mode" 0 3
else
    run_case direct3d9 0 3
    run_case direct3d10 0 3
    run_case direct3d11 0 3
    run_case direct3d11 1 3
fi
printf 'WINETONG_TROPICS_DONE failures=%d\n' "$failures"
