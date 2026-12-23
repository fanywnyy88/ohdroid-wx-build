#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu

fixture=/usr/local/libexec/winetong-swapchain
test -r /run/winetong/dxvk-ready
game="${WINEPREFIX:?}/drive_c/.wt-swapchain-test"
mkdir -p -- "$game"
install -m 0644 -- "$fixture/swapchain32.exe" "$fixture/swapchain64.exe" "$game/"
cd -- "$game"

# Match the product control service's DXVK environment. The probes join the
# existing shell desktop through the default desktop set by wine-session.
export WINEDLLOVERRIDES='d3d9,d3d10core,d3d11,dxgi=n'
export VK_DRIVER_FILES=/usr/local/libexec/winetong-venus.json
export UML_VENUS_GRAPHICS_COMPAT=1 DXVK_LOG_PATH=none

failures=0
for bits in 32 64; do
    for api in d3d9 d3d10.0 d3d10.1 d3d11.0; do
        status=0
        printf 'WINETONG_SWAPCHAIN_CASE api=%s bits=%s\n' "$api" "$bits"
        timeout --kill-after=5s 100s wine "C:\\.wt-swapchain-test\\swapchain$bits.exe" "$api" || status=$?
        printf 'WINETONG_SWAPCHAIN_CASE_DONE api=%s bits=%s status=%s\n' "$api" "$bits" "$status"
        if [ "$status" -ne 0 ]; then
            failures=$((failures + 1))
        fi
    done
done
printf 'WINETONG_SWAPCHAIN_DONE failures=%s\n' "$failures"
exit "$((failures != 0))"
