// SPDX-License-Identifier: GPL-2.0-or-later
// Adapted from Kernarium bed988d66df0b767f0b508db6bada10fbda86707,
// Andarium/AndariumCore/Sources/AndariumCore/GuestRotation.swift.

const rotationState: string = `
set -e
state=/data/local/tmp/ohdroid-fold-rotation
wait_rotation() {
    remaining=50
    while [ "$(wm user-rotation)" != "$1" ]; do
        [ "$remaining" -gt 0 ] || return 1
        remaining=$((remaining - 1))
        sleep 0.05
    done
}
check_settings() {
    case "$automatic" in null|0|1) ;; *) return 1 ;; esac
    case "$angle" in null|0|1|2|3) ;; *) return 1 ;; esac
    case "$fixed" in default|disabled|enabled|enabled_if_no_auto_rotation) ;; *) return 1 ;; esac
}
`;

export function foldRotationCommand(expanded: boolean, rotation: number): string {
  if (expanded) {
    const turn = ((rotation % 4) + 4) % 4;
    return rotationState + `
if [ ! -f "$state" ]; then
    automatic=$(settings get system accelerometer_rotation)
    angle=$(settings get system user_rotation)
    fixed=$(wm fixed-to-user-rotation)
    check_settings
    umask 077
    printf '%s\n%s\n%s\n' "$automatic" "$angle" "$fixed" > "$state.new"
    mv "$state.new" "$state"
fi
wm fixed-to-user-rotation enabled
wm user-rotation lock ${turn}
wait_rotation 'lock ${turn}'
echo applied
`;
  }
  return rotationState + `
if [ -f "$state" ]; then
    { read -r automatic; read -r angle; read -r fixed; } < "$state"
    check_settings
    wm fixed-to-user-rotation "$fixed"
    target=$angle
    [ "$target" != null ] || target=0
    wm user-rotation lock "$target"
    wait_rotation "lock $target"
    if [ "$automatic" = 1 ]; then
        wm user-rotation free
        wait_rotation free
    fi
    if [ "$angle" = null ]; then settings delete system user_rotation; fi
    if [ "$automatic" = null ]; then settings delete system accelerometer_rotation; fi
    rm "$state"
fi
echo applied
`;
}
