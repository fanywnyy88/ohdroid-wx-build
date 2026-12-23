#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# < 4 || $# > 5 )) || [[ $3 != 2 && $3 != 4 ]]; then
    printf 'usage: %s HDC TARGET 2|4 NEW_LOG_DIR [PROBE_NAME]\n' "$0" >&2
    exit 2
fi

hdc=$1
target=$2
cpus=$3
out=$4
bundle=app.hackeris.umlminimal
ability="aa start -b $bundle -a EntryAbility"

case "$cpus" in
    2) probes=(tlb_runs uaccess_userfaultfd write_only_mapping) ;;
    4) probes=(uaccess_fork_cow uaccess_fork_isolation) ;;
esac
if (( $# == 5 )); then
    if ! printf '%s\n' "${probes[@]}" | grep -Fxq -- "$5"; then
        printf 'unexpected probe %s for %s vCPUs\n' "$5" "$cpus" >&2
        exit 2
    fi
    probes=("$5")
fi
mkdir -- "$out"

remote() { timeout 30 "$hdc" -t "$target" shell "$@"; }

wait_for() {
    local pattern=$1 deadline=$((SECONDS + $2))
    while (( SECONDS < deadline )); do
        remote "hilog -x -P $pid -T UMLConsole,UMLShell" > "$log"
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

failed=0
for probe in "${probes[@]}"; do
    log="$out/$probe.log"
    verdict=pass
    remote "aa force-stop $bundle" >/dev/null
    remote "$ability --ps umlShell boot" >/dev/null
    pid=$(remote "pidof $bundle" | tr -d '\r')
    [[ $pid =~ ^[1-9][0-9]*$ ]]
    if wait_for 'UMLConsole: UML_KERNARIUM_ARM_MEMORY_READY$' 60 &&
        grep -Eq "UMLConsole: UML_KERNARIUM_ARM_MEMORY_ENV=aarch64,0-$((cpus - 1))$" "$log" &&
        grep -Eq 'UMLConsole: Memory: [0-9]+K/1048576K available' "$log"; then
        remote "$ability --ps umlInput $probe" >/dev/null
        limit=135
        if [[ $probe == tlb_runs ]]; then limit=315; fi
        wait_for 'UMLConsole: UML_KERNARIUM_ARM_MEMORY_INIT_EXIT=[0-9]+$' "$limit" || verdict=fail
    else
        verdict=fail
    fi
    if ! grep -Eq "UMLConsole: UML_KERNARIUM_ARM_MEMORY_EXIT=$probe,0$" "$log"; then
        verdict=fail
    fi
    if [[ $(remote "pidof $bundle" | tr -d '\r' || true) == "$pid" ]]; then
        remote "$ability --ps umlControl abort" >/dev/null
        wait_for 'UMLShell: worker_result .*verify=0 errno=0 .*entry=2 shutdown=0$' 30 || verdict=fail
    else
        verdict=fail
    fi
    if grep -E 'WARNING:|BUG:|Oops|Call Trace:|Kernel panic' "$log"; then verdict=fail; fi
    printf '%s %s vcpus=%s log=%s\n' "$verdict" "$probe" "$cpus" "$log"
    if [[ $verdict == fail ]]; then failed=1; fi
done
exit "$failed"
