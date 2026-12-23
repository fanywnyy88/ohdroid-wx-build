#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s HDC TARGET HILOG_FILE HVC_PAYLOAD_DIR\n' "$0" >&2
    exit 2
fi

hdc=$1
target=$2
log=$3
payload=$4/reader.py
bundle=app.hackeris.umlminimal
ability="aa start -b $bundle -a EntryAbility"
remote() { timeout 30 "$hdc" -t "$target" shell "$@"; }
input() { remote "$ability --ps umlInput '$1'" >/dev/null; }

pid=$(remote "pidof $bundle" | tr -d '\r')
[[ $pid =~ ^[1-9][0-9]*$ ]]
mkdir -p -- "$(dirname -- "$log")"
snapshot=$(mktemp)
trap 'unlink "$snapshot"' EXIT
run_id=${snapshot##*.}
guest="/run/kernarium-console-$run_id"
remote "hilog -x -P $pid -T UMLConsole,UMLShell" > "$log"
grep -Eq 'UMLConsole: Memory: [0-9]+K/1048576K available' "$log"

wait_for() {
    local pattern=$1 deadline=$((SECONDS + $2))
    while (( SECONDS < deadline )); do
        remote "hilog -x -P $pid -T UMLConsole,UMLShell" > "$snapshot"
        if grep -Eq "$pattern" "$snapshot"; then
            return
        fi
        sleep 1
    done
    cat "$snapshot" >> "$log"
    printf 'console probe timed out waiting for %s\n' "$pattern" >&2
    return 1
}

read -r sha _ < <(sha256sum "$payload")
input "test \"\$(tty)\" = /dev/hvc0 && test \"\$(cat /sys/devices/system/cpu/online)\" = 0-3 && mkdir -m 700 $guest && printf %s $(base64 -w0 "$payload") | base64 -d >$guest/reader.py && printf \"%s  %s\\n\" $sha $guest/reader.py | sha256sum -c"
wait_for "UMLConsole: .*$guest/reader.py: OK$" 30

for round in 1 2; do
    step="$run_id,$round"
    input "stty -echo && printf \"UML_HVC_INPUT_READY=$step\\n\" && timeout -k 5 120 taskset -c 1 python3 -B $guest/reader.py 16384; printf \"UML_HVC_INPUT_EXIT=$step,%s\\n\" \$?; stty echo"
    wait_for "UMLConsole: .*UML_HVC_INPUT_READY=$step$" 30
    remote "$ability --ps umlControl console-probe" >/dev/null
    wait_for "UMLConsole: .*UML_HVC_INPUT_EXIT=$step,[0-9]+$" 130
    tail_from_ready=$(sed -n "/UMLConsole: .*UML_HVC_INPUT_READY=$step\$/,$ p" "$snapshot")
    printf '%s\n' "$tail_from_ready" >> "$log"
    printf '%s\n' "$tail_from_ready" | awk -v step="$step" '
        /UMLShell: console_probe bytes=1048576 blocked=[1-9][0-9]* errno=0$/ { written = 1 }
        /UMLConsole: stream lines=16384 got=16384 bad=0 first=None$/ { received = 1 }
        $0 ~ "UML_HVC_INPUT_EXIT=" step ",0$" { done = 1 }
        END { exit !(written && received && done) }
    '
done
if grep -E 'WARNING:|BUG:|Oops|Call Trace:|Kernel panic|detected stalls on CPUs' "$log"; then
    exit 1
fi
printf 'UML_HVC_INPUT_VERDICT=pass\n'
