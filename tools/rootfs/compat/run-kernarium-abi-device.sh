#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

cpus=${6-1}
if [[ ( $# == 5 && ( $3 == arm || $3 == arm-full || $3 == arm64-abi || $3 == arm64-tbi-off || $3 == user-memory ||
      $3 == smp || $3 == hotplug || $3 == mmu-stress || $3 == shared-memory || $3 == futex-vmas ||
      $3 == ubd-memory || $3 == ext4-reclaim-4k || $3 == ext4-reclaim-1k || $3 == vsock ||
      $3 == linux-config || $3 == linux-hardening ) ) ||
      ( $# == 6 && $3 == arm-full && $cpus =~ ^([1-9]|[1-5][0-9]|6[0-4])$ ) ]]; then
    payload=$(realpath -- "$5")
elif [[ $# != 4 || ( $3 != x86 && $3 != x86-memory && $3 != x86-slice ) ]]; then
    printf 'usage: %s HDC TARGET arm HILOG_FILE ARM_PROBE_DIR\n' "$0" >&2
    printf '       %s HDC TARGET arm-full HILOG_FILE ARM_PROBE_DIR [ONLINE_CPUS]\n' "$0" >&2
    printf '       %s HDC TARGET arm64-abi|arm64-tbi-off|user-memory HILOG_FILE ARM64_PAYLOAD_DIR\n' "$0" >&2
    printf '       %s HDC TARGET smp|hotplug|mmu-stress|shared-memory|futex-vmas HILOG_FILE SMP_PROBE_DIR\n' "$0" >&2
    printf '       %s HDC TARGET ubd-memory|ext4-reclaim-4k|ext4-reclaim-1k HILOG_FILE STORAGE_PAYLOAD_DIR\n' "$0" >&2
    printf '       %s HDC TARGET vsock HILOG_FILE VSOCK_PAYLOAD_DIR\n' "$0" >&2
    printf '       %s HDC TARGET linux-config HILOG_FILE LINUX_CONFIG_PAYLOAD_DIR\n' "$0" >&2
    printf '       %s HDC TARGET linux-hardening HILOG_FILE LINUX_HARDENING_PAYLOAD_DIR\n' "$0" >&2
    printf '       %s HDC TARGET x86|x86-memory|x86-slice HILOG_FILE\n' "$0" >&2
    exit 2
fi

hdc=$1
target=$2
abi=$3
log=$4
bundle=app.hackeris.umlminimal
ability="aa start -b $bundle -a EntryAbility"
remote() { timeout 30 "$hdc" -t "$target" shell "$@"; }
input() { remote "$ability --ps umlInput '$1'" >/dev/null; }

if [[ $abi == x86* ]]; then
    if [[ -n $(remote "pidof $bundle" | tr -d '\r' || true) ]]; then
        printf 'stop the installed diagnostic app before the x86 boot test\n' >&2
        exit 2
    fi
    remote "$ability --ps umlShell boot"
    for _ in {1..25}; do
        pid=$(remote "pidof $bundle" | tr -d '\r' || true)
        if [[ $pid =~ ^[1-9][0-9]*$ ]]; then break; fi
        sleep 1
    done
else
    pid=$(remote "pidof $bundle" | tr -d '\r')
fi
if [[ ! $pid =~ ^[1-9][0-9]*$ ]]; then
    printf 'could not identify the running diagnostic app\n' >&2
    exit 2
fi

mkdir -p -- "$(dirname -- "$log")"
retain_boot=0
tags=UMLConsole,UMLShell
if [[ $abi != x86* ]]; then
    scratch=$(mktemp -d)
    trap 'rm -rf -- "$scratch"' EXIT
    run_id=${scratch##*.}
    guest="/run/kernarium-abi-$run_id"
    files=(run-kernarium-abi)
    tar_options=()
    args=$abi
    limit=1260
    chunk_size=768
    memory_kib=1048576
    case "$abi" in
        arm) files+=(arm-64k arm-4k) ;;
        arm-full)
            files+=(arm-64k arm-4k aarch32_guest_probe.py aarch64_dirty.s)
            args+=" $cpus"
            ;;
        arm64-abi)
            files+=(ptrace_pstate_probe.py ptrace_syscall_args signal_restart_probe.py signal_unwind
                tagged_addr vdso vdso_libc native_window_unmap_probe.py)
            retain_boot=1; limit=1300
            ;;
        arm64-tbi-off) files+=(tagged_addr); retain_boot=1; limit=270 ;;
        user-memory) files+=(user_strings_probe.py stack_pointer); retain_boot=1; limit=270 ;;
        smp) files+=(guest_ipi_wakeup.py code_change fork_flush) ;;
        hotplug) files+=(check-cpu-hotplug.py guest_ipi_wakeup.py) ;;
        mmu-stress) files+=(shared_mmap_stress fork_cow_coherence); limit=600 ;;
        shared-memory) files+=(bpf_callbacks_probe.py shared_memory_probe shared-memory.expected); retain_boot=1; limit=1100 ;;
        futex-vmas)
            files+=(futex_atomic exit_shared_vmas)
            retain_boot=1; limit=430
            # Fit each command below the guest tty's 4096-byte canonical line limit.
            chunk_size=3072
            ;;
        ubd-memory) files+=(ubd_request_memory_probe.py); retain_boot=1; memory_kib=524288; limit=330 ;;
        ext4-reclaim-4k|ext4-reclaim-1k)
            files+=(ext4_prealloc_reclaim_probe.py); retain_boot=1; memory_kib=524288; limit=930 ;;
        vsock)
            files+=(vsock_server.py); retain_boot=1; memory_kib=524288; limit=250; tags+=,UMLVsock,UMLVirtio ;;
        linux-config)
            files+=(kernel-config-linux xfs.img btrfs.img)
            retain_boot=1; memory_kib=524288; limit=230; chunk_size=3072
            tar_options=(--sparse)
            ;;
        linux-hardening)
            files+=(kernel-config-hardening user_strings_probe.py stack_pointer signal_restart_probe.py signal_unwind)
            retain_boot=1; limit=550; chunk_size=3072
            ;;
    esac
    if (( retain_boot )); then
        remote "hilog -x -P $pid -T $tags" > "$log"
        if ! grep -Eq "UMLConsole: Memory: [0-9]+K/${memory_kib}K available" "$log"; then
            printf 'could not verify the diagnostic guest RAM in %s\n' "$log" >&2
            exit 1
        fi
    fi
    tar "${tar_options[@]}" -C "$payload" -czf "$scratch/payload.tar.gz" "${files[@]}"
    read -r sha _ < <(sha256sum "$scratch/payload.tar.gz")
    input "mkdir -m 700 $guest && : >$guest/payload.tar.gz"
    while IFS= read -r chunk; do
        input "printf %s $chunk | base64 -d >>$guest/payload.tar.gz"
    done < <(base64 -w "$chunk_size" "$scratch/payload.tar.gz"; printf '\n')
    input "(cd $guest && printf \"%s  payload.tar.gz\\n\" $sha | sha256sum -c && tar -xzf payload.tar.gz && ./run-kernarium-abi $args); printf \"UML_KERNARIUM_ARM_HVC_EXIT=$run_id,%s\\n\" \$?"
    marker="UML_KERNARIUM_ARM_HVC_EXIT=$run_id,"
else
    marker=UML_KERNARIUM_X86_EXIT=
    limit=340
    if [[ $abi == x86-memory ]]; then limit=1260; fi
    if [[ $abi == x86-slice ]]; then
        limit=1500
        retain_boot=1
        hvc_round=1
        scratch=$(mktemp -d)
        trap 'rm -rf -- "$scratch"' EXIT
        : >"$log"
    fi
fi

deadline=$((SECONDS + limit))
while (( SECONDS < deadline )); do
    if (( retain_boot )); then
        # A full guest probe suite can roll the boot lines out of hilog's ring.
        remote "hilog -x -P $pid -T $tags" > "$scratch/snapshot"
        awk '!seen[$0]++' "$log" "$scratch/snapshot" > "$scratch/merged"
        cat "$scratch/merged" > "$log"
    else
        remote "hilog -x -P $pid -T UMLConsole,UMLShell" > "$log"
    fi
    if [[ $abi == x86* ]] && grep -E 'UMLConsole: UML_X86_INIT_PROBE_EXIT=[1-9][0-9]*$' "$log"; then
        exit 1
    fi
    if [[ $abi == x86-slice && $hvc_round -le 2 ]] &&
        grep -q "UMLConsole: UML_KERNARIUM_X86_HVC_READY=$hvc_round$" "$log"; then
        remote "$ability --ps umlControl console-probe" >/dev/null
        hvc_round=$((hvc_round + 1))
    fi
    if grep -E "UMLConsole: ${marker}[0-9]+$" "$log"; then
        if [[ $abi == x86* ]]; then
            grep -q 'UMLConsole: UML_X86_LINUX_ABI=pass$' "$log" || exit 1
            if grep -F 'Attempted to relay unknown signal' "$log"; then
                exit 1
            fi
        fi
        if [[ $abi == x86-memory || $abi == x86-slice ]]; then
            grep -q 'UMLConsole: UML_KERNARIUM_ABI_ENV=x86_64,0-3$' "$log" || exit 1
            if grep -E 'WARNING:|BUG:|Oops|Call Trace:|Kernel panic' "$log"; then
                exit 1
            fi
        fi
        if [[ $abi == x86-slice ]] && grep -q "UMLConsole: ${marker}0$" "$log"; then
            [[ $hvc_round == 3 ]] || exit 1
            grep -Eq 'UMLConsole: Memory: [0-9]+K/1048576K available' "$log" || exit 1
            grep -q 'UMLConsole: UML_KERNARIUM_X86_UBD=pass bytes=262144$' "$log" || exit 1
            for round in 1 2; do
                grep -q "UMLConsole: UML_KERNARIUM_X86_HVC_PASS=$round$" "$log" || exit 1
            done
            if [[ $(grep -Ec 'UMLShell: console_probe bytes=1048576 blocked=[1-9][0-9]* errno=0$' "$log") -ne 2 ]] ||
                ! grep -q 'UMLConsole: UML_X86_INIT_PROBE_EXIT=0$' "$log"; then
                sleep 2
                continue
            fi
        fi
        if (( retain_boot )); then
            if grep -E 'WARNING:|BUG:|Oops|Call Trace:|Kernel panic|remap_vmalloc_range: memory from|Darwin: .*failed' "$log"; then
                exit 1
            fi
        fi
        if [[ $abi == futex-vmas ]] && grep -E 'Illegal instruction|detected stalls on CPUs' "$log"; then
            exit 1
        fi
        if [[ $abi == ubd-memory || $abi == ext4-reclaim-* ]]; then
            if grep -E 'page allocation failure|EXT4-fs (error|warning)|Darwin POSIX|Kernel mode fault' "$log"; then
                exit 1
            fi
        fi
        if [[ $abi == linux-config ]] && grep -E 'BTRFS (critical|error)|XFS .*([Cc]orruption|I/O error)|Buffer I/O error' "$log"; then
            exit 1
        fi
        if [[ $abi == vsock ]] && grep -q "UMLConsole: ${marker}0$" "$log"; then
            grep -q 'UMLConsole: UML_KERNARIUM_VSOCK_GUEST_READY=yes$' "$log" || exit 1
            if grep -Eq 'UMLVirtio: backend_error=|UMLVsock: echo_bytes=.*errno=[1-9][0-9]*$' "$log"; then
                exit 1
            fi
            if ! grep -q 'UMLVsock: echo_bytes=67108864 errno=0$' "$log"; then
                sleep 2
                continue
            fi
        fi
        grep -q "UMLConsole: ${marker}0$" "$log"
        exit
    fi
    if [[ $(remote "pidof $bundle" | tr -d '\r' || true) != "$pid" ]]; then
        printf 'the diagnostic app exited before reporting a result in %s\n' "$log" >&2
        exit 1
    fi
    sleep 2
done
printf 'timed out waiting for the diagnostic guest result in %s\n' "$log" >&2
exit 1
