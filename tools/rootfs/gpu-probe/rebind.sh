#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -u

busybox=/bin/busybox
mode=$1
prefix=$2
success=$3
shift 3

fail()
{
    echo "${prefix}_ERROR step=$1"
    while :; do "$busybox" sleep 60; done
}

card=/dev/dri/card0
parent=$("$busybox" readlink -f "/sys/class/drm/${card##*/}/device") || fail drm-parent
[ -n "$parent" ] || fail drm-parent

case "$mode" in
    transport)
        driver=/sys/bus/platform/drivers/virtio-uml
        [ "$("$busybox" readlink -f "$parent/driver")" = "$driver" ] || fail transport-driver
        device=${parent##*/}
        ;;
    driver)
        driver=/sys/bus/virtio/drivers/virtio_gpu
        device=
        for candidate in "$driver"/virtio[0-9]*; do
            [ -L "$candidate" ] || continue
            path=$("$busybox" readlink -f "$candidate") || continue
            # DRM associates the card with the Virtio device's transport parent.
            if [ "${path%/*}" = "$parent" ]; then
                device=${path##*/}
                break
            fi
        done
        ;;
    *) fail arguments ;;
esac
[ -n "$device" ] || fail virtio-device
[ -w "$driver/unbind" ] && [ -w "$driver/bind" ] || fail bind-controls

run_scanout()
{
    local phase=$1
    shift
    local log="/tmp/rebind-$phase.log"
    echo "${prefix}_SCANOUT phase=$phase device=$device card=$card"
    UML_KMS_CARD="$card" "$@" >"$log" 2>&1 &
    guest=$!
    for second in 1 2 3 4 5 6 7 8 9 10; do
        if "$busybox" grep -Fq "$success" "$log"; then
            "$busybox" cat "$log"
            return
        fi
        kill -0 "$guest" 2>/dev/null || break
        "$busybox" sleep 1
    done
    "$busybox" cat "$log"
    fail "$phase"
}

run_scanout before "$@"
kill "$guest" || fail stop-client
wait "$guest" 2>/dev/null || :
printf '%s\n' "$device" >"$driver/unbind" || fail unbind
[ ! -e "$driver/$device" ] && [ ! -e "$card" ] || fail removed-card
echo "${prefix}_UNBOUND device=$device"
printf '%s\n' "$device" >"$driver/bind" || fail bind
[ -L "$driver/$device" ] || fail rebound-driver
card=
for entry in /sys/class/drm/card[0-9]*; do
    node=/dev/dri/${entry##*/}
    [ -c "$node" ] || continue
    if [ "$("$busybox" readlink -f "$entry/device")" = "$parent" ]; then
        card=$node
        break
    fi
done
[ -n "$card" ] || fail recreated-card
run_scanout after "$@"
echo "${prefix}_RESULT=pass"
wait "$guest"
