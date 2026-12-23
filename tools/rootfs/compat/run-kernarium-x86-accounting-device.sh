#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s HDC TARGET NEW_LOG_DIR\n' "$0" >&2
    exit 2
fi

hdc=$1
target=$2
out=$3
bundle=app.hackeris.umlminimal
mkdir -- "$out"

remote() { timeout 30 "$hdc" -t "$target" shell "$@"; }

wait_for() {
    local pattern=$1 deadline=$((SECONDS + $2))
    while (( SECONDS < deadline )); do
        remote "hilog -x -P $pid -T UMLConsole,UMLShell,UMLX86" > "$log"
        if grep -Eq "$pattern" "$log"; then return 0; fi
        if [[ $(remote "pidof $bundle" | tr -d '\r' || true) != "$pid" ]]; then
            printf 'diagnostic app exited before %s in %s\n' "$pattern" "$log" >&2
            return 1
        fi
        sleep 2
    done
    printf 'timed out waiting for %s in %s\n' "$pattern" "$log" >&2
    return 1
}

declare -A registrations writes
for mode in bare text rwx data code; do
    log="$out/$mode.log"
    remote "aa force-stop $bundle" >/dev/null
    remote "aa start -b $bundle -a EntryAbility --ps umlShell boot" >/dev/null
    pid=$(remote "pidof $bundle" | tr -d '\r')
    [[ $pid =~ ^[1-9][0-9]*$ ]]
    wait_for 'UMLConsole: UML_X86_ACCOUNTING_READY$' 60
    grep -q 'UMLConsole: UML_KERNARIUM_ABI_ENV=x86_64,0-3$' "$log"
    grep -q 'UMLConsole: UML_X86_LINUX_ABI=pass$' "$log"
    remote "aa start -b $bundle -a EntryAbility --ps umlInput $mode" >/dev/null
    wait_for "UMLConsole: UML_X86_ACCOUNTING_GUEST_DONE=$mode,[0-9]+$|UMLConsole: UML_X86_INIT_PROBE_EXIT=[1-9][0-9]*$" 200
    grep -q "UMLConsole: UML_X86_ACCOUNTING_GUEST_DONE=$mode,0$" "$log"
    case "$mode" in
        bare|text|rwx) grep -q "UMLConsole: fork-flush: mode=$mode forks=1000$" "$log" ;;
        data|code)
            files=1
            if [[ $mode == data ]]; then files=2; fi
            grep -q "UMLConsole: page-cache-flush: mode=$mode files=$files$" "$log"
            grep -q "UMLConsole: page-cache-flush: mode=$mode failed=0 verdict=ok$" "$log"
            ;;
    esac
    remote "aa start -b $bundle -a EntryAbility --ps umlControl abort" >/dev/null
    wait_for 'UMLShell: worker_result .*verify=0 errno=0 .*entry=2 shutdown=0$' 30
    if grep -E 'WARNING:|BUG:|Oops|Call Trace:|Kernel panic' "$log"; then exit 1; fi
    counts=$(sed -n 's/.*UMLX86: uml-x86 accounting holder_registrations=\([0-9][0-9]*\) kernel_frame_writes=\([0-9][0-9]*\)$/\1 \2/p' "$log")
    if [[ ! $counts =~ ^([0-9]+)\ ([0-9]+)$ ]]; then
        printf 'expected one session accounting line in %s\n' "$log" >&2
        exit 1
    fi
    registrations[$mode]=${BASH_REMATCH[1]}
    writes[$mode]=${BASH_REMATCH[2]}
    printf '%s holder_registrations=%s kernel_frame_writes=%s\n' "$mode" "${registrations[$mode]}" "${writes[$mode]}"
done

text_delta=$((registrations[text] - registrations[bare]))
rwx_delta=$((registrations[rwx] - registrations[bare]))
printf 'holder registration deltas text=%+d rwx=%+d\n' "$text_delta" "$rwx_delta"
printf 'kernel frame writes data=%d code=%d\n' "${writes[data]}" "${writes[code]}"
(( text_delta < 250 && rwx_delta >= 500 && writes[data] == 0 && writes[code] > 0 ))
