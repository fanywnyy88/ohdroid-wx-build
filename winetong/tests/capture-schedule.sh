#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Diagnostic initramfs helper. Run "trace" from guest init and "probe" from Wine's session.
set -eu

directory=/run/winetong-schedule
trace=/sys/kernel/tracing
case "${1:-}" in
    trace)
        mkdir -p "$directory"
        mount -t tracefs -o mode=0711 tracefs "$trace"
        echo 0 > "$trace/tracing_on"
        echo mono > "$trace/trace_clock"
        echo 8192 > "$trace/buffer_size_kb"
        echo 1 > "$trace/options/record-tgid"
        chgrp winetong "$trace/trace_marker"
        mkfifo -m 0600 "$directory/start" "$directory/ready" "$directory/done"
        chown winetong "$directory/start" "$directory/ready" "$directory/done"
        read -r notice < "$directory/start"
        : > "$trace/trace"
        for event in sched_switch sched_wakeup sched_wakeup_new; do
            echo 1 > "$trace/events/sched/$event/enable"
        done
        echo 1 > "$trace/tracing_on"
        echo ready > "$directory/ready"
        read -r result < "$directory/done"
        echo 0 > "$trace/tracing_on"
        for event in sched_switch sched_wakeup sched_wakeup_new; do
            echo 0 > "$trace/events/sched/$event/enable"
        done
        echo "WT_SCHED_STATUS probe=$result"
        cat "$trace/trace" > "$directory/trace.txt"
        echo "WT_SCHED_RAW bytes=$(wc -c < "$directory/trace.txt")"
        gzip -1 -c "$directory/trace.txt" > "$directory/trace.gz" ||
            /usr/local/libexec/winetong-trace/busybox gzip -c "$directory/trace.txt" > "$directory/trace.gz" ||
            { echo 'WT_SCHED_FAIL gzip'; exit 1; }
        base64 -w 448 "$directory/trace.gz" > "$directory/trace.b64"
        index=0
        while IFS= read -r chunk || [ -n "$chunk" ]; do
            index=$((index + 1))
            printf 'WT_SCHED_DATA %d %s\n' "$index" "$chunk"
            if [ $((index % 4)) -eq 0 ]; then
                sleep 0.08
            fi
        done < "$directory/trace.b64"
        echo "WT_SCHED_END chunks=$index"
        ;;
    probe)
        for attempt in $(seq 1 80); do
            windows=$(xwininfo -root -tree)
            desktop=$(printf '%s\n' "$windows" | awk 'tolower($0) ~ /"winetong - wine desktop"/ {print $1; exit}')
            rear=$(printf '%s\n' "$windows" | awk '/"WineTong PE32\+ desktop probe"/ {print $1; exit}')
            front=$(printf '%s\n' "$windows" | awk '/"WineTong PE32 desktop probe"/ {print $1; exit}')
            if [ -n "$desktop" ] && [ -n "$rear" ] && [ -n "$front" ]; then
                sleep 1
                test -p "$directory/start"
                echo start > "$directory/start"
                read -r notice < "$directory/ready"
                result=0
                /usr/local/libexec/winetong-compare "$desktop" "$rear" "$front" "$trace/trace_marker" || result=$?
                echo "$result" > "$directory/done"
                exit "$result"
            fi
            sleep 1
        done
        echo 'WT_SCHED_FAIL missing test windows'
        exit 1
        ;;
    *)
        echo "usage: $0 trace|probe" >&2
        exit 2
        ;;
esac
