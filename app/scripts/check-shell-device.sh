#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Drive the UML Minimal Alpine terminal on a device.
#
# Usage:
#   bash app/scripts/check-shell-device.sh DEVICE NEW_LOG_DIRECTORY
#
# The app must already be installed. The script starts the Alpine session,
# waits for ULIX_GUEST_READY, runs uname -m and exits the guest through the
# console, then checks the worker result.
set -euo pipefail
export LC_ALL=C

if (( $# != 2 )); then
    printf 'usage: %s DEVICE NEW_LOG_DIRECTORY\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
device=$1
out=$2
deveco=${DEVECO_HOME:-$(sed -n 's/^DEVECO_HOME=//p' "$root/app/.env" | head -1)}
deveco=${deveco%\"}
deveco=${deveco#\"}
hdc="$deveco/sdk/default/openharmony/toolchains/hdc"
test -x "$hdc"
mkdir -- "$out"

bundle=app.hackeris.umlminimal

remote() { "$hdc" -t "$device" shell "$@"; }

# hilog prefixes each record with its owning bundle. A tag-only filter also
# picks up other installed apps that log with the same UML tags.
app_log() {
    local log
    log=$(remote hilog -x -T "$1")
    printf '%s\n' "$log" | rg -F -- "$bundle/" || true
}

refresh() {
    app_log UMLConsole | sort > "$out/console-all.log"
    app_log UMLShell | sort > "$out/shell-all.log"
    comm -13 "$out/console-before.log" "$out/console-all.log" > "$out/console.log"
    comm -13 "$out/shell-before.log" "$out/shell-all.log" > "$out/shell.log"
}

wait_for() {
    local log=$1 pattern=$2 deadline=$((SECONDS + $3))
    while (( SECONDS < deadline )); do
        refresh
        if rg -- "$pattern" "$out/$log.log"; then
            return 0
        fi
        if rg -q 'start_result=-|worker_result.*errno=[1-9]|cannot open Alpine disk' "$out/shell.log"; then
            break
        fi
        sleep 1
    done
    tail -40 "$out/console.log" >&2
    cat "$out/shell.log" >&2
    return 1
}

input() {
    remote aa start -b "$bundle" -a EntryAbility --ps umlInput "$1"
}

app_log UMLConsole | sort > "$out/console-before.log"
app_log UMLShell | sort > "$out/shell-before.log"
remote aa start -b "$bundle" -a EntryAbility --ps umlShell alpine | tee "$out/launch.log"
rg -q '^start ability successfully' "$out/launch.log"
wait_for shell 'start_result=[1-9][0-9]*$' 15
wait_for console 'ULIX_GUEST_READY' 120
input 'uname -m'
wait_for console 'aarch64' 30
input 'exit 0'
wait_for shell 'worker_result.*errno=0' 60
printf 'Alpine terminal check passed\n'
