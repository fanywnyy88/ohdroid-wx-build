#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Summarize one WineTong process's scheduler capture from hilog."""

import argparse
import base64
from collections import defaultdict
import gzip
from pathlib import Path
import re
from statistics import median


def recorded_moves(log):
    owners = {}
    moves = {}
    active = None
    for line in log.splitlines():
        if match := re.search(r"MOVE_OWNER role=(\w+) conn=(\w+) pid=(\d+)", line):
            owners[match[2]] = (match[1], int(match[3]))
        elif match := re.search(r"MOVE_NATURAL i=(\d+) y=(\d+) (begin|end)", line):
            active = int(match[1]) if match[3] == "begin" else None
            if active is not None:
                moves[active] = ("rear" if match[2] == "40" else "desktop", [])
        elif active is not None and (match := re.search(
            r"MOVE_WIRE i=(\d+) t=(\d+) conn=(\w+) op=(\w+) target=(\w+)", line
        )) and int(match[1]) == active:
            moves[active][1].append((float(match[2]), match[3], match[4], match[5]))
    return owners, moves


def read_trace(log):
    chunks = {int(i): chunk for i, chunk in re.findall(r"WT_SCHED_DATA (\d+) ([A-Za-z0-9+/=]+)", log)}
    end = re.search(r"WT_SCHED_END chunks=(\d+)", log)
    if not end or not chunks or set(chunks) != set(range(1, int(end[1]) + 1)):
        raise ValueError("incomplete scheduler capture")
    return gzip.decompress(base64.b64decode("".join(chunks[i] for i in sorted(chunks)))).decode()


def trace_events(trace):
    entries = re.search(r"entries-in-buffer/entries-written:\s*(\d+)/(\d+)", trace)
    if not entries or entries[1] != entries[2]:
        raise ValueError("missing trace entries or overwritten ring buffer")
    event = re.compile(
        r"-(\d+)\s+(?:\(\s*([\d-]+)\)\s+)?\[000\].*?\s(\d+\.\d+): (\w+): (.*)"
    )
    switch = re.compile(r"prev_pid=(\d+).*?prev_state=(\S+) ==> .*?next_pid=(\d+)")
    markers, changes, groups = {}, [], {}
    for line in trace.splitlines():
        if not (match := event.search(line)):
            continue
        tid, tgid, seconds, name, detail = match.groups()
        if tgid and tgid.isdecimal():
            groups[int(tid)] = int(tgid)
        time = float(seconds) * 1000
        if marker := re.search(r"WT_MOVE i=(\d+) y=\d+ (begin|end)", detail):
            markers[(int(marker[1]), marker[2])] = time
        elif name == "sched_switch" and (pair := switch.search(detail)):
            changes.append((time, int(pair[1]), "queued" if pair[2].startswith("R") else "blocked"))
            changes.append((time, int(pair[3]), "running"))
        elif name in ("sched_wakeup", "sched_wakeup_new") and (wake := re.search(r"\bpid=(\d+)", detail)):
            changes.append((time, int(wake[1]), "queued"))
    return markers, changes, groups


def time_by_state(changes, groups, pid, start, end):
    totals = defaultdict(float)
    states = {}
    previous = start
    for time, tid, state in changes:
        if time >= end:
            break
        if groups.get(tid, tid) != pid:
            continue
        if time > start:
            current = next((value for value in ("running", "queued", "blocked") if value in states.values()), "unknown")
            totals[current] += time - previous
            previous = time
        if state != "queued" or states.get(tid) != "running":
            states[tid] = state
    current = next((value for value in ("running", "queued", "blocked") if value in states.values()), "unknown")
    totals[current] += end - previous
    return totals


def summarize(log, trace):
    owners, moves = recorded_moves(log)
    markers, changes, groups = trace_events(trace)
    snapshots = defaultdict(list)
    for number, (role, wire) in moves.items():
        begin, end = markers.get((number, "begin")), markers.get((number, "end"))
        config = next((stamp for stamp, _, op, target in wire if op == "Configure" and target == "front"), None)
        drawing = [
            (stamp, owners[conn][1]) for stamp, conn, op, target in wire
            if target == role and conn in owners and owners[conn][0] == role
            and op in ("ShmPutImage", "FillRect", "CopyArea", "PutImage")
        ]
        expose = next((
            stamp for stamp, conn, op, target in wire
            if op == "Expose" and target == role and owners.get(conn, (None,))[0] == role
        ), None)
        if None in (begin, end, config, expose) or not drawing:
            continue
        first, pid = drawing[0]
        last, last_pid = drawing[-1]
        if pid != last_pid or not begin - 2 <= config <= expose <= first <= last <= end + 2:
            continue
        first_state = time_by_state(changes, groups, pid, expose, first)
        full_state = time_by_state(changes, groups, pid, expose, last)
        values = [expose - config, first - expose, last - expose]
        values.extend(first_state[state] for state in ("queued", "running", "blocked", "unknown"))
        values.extend(full_state[state] for state in ("queued", "running", "blocked", "unknown"))
        snapshots[role].append(values)
        print(f"{number:2} {role:7} pid={pid}: " + " ".join(f"{value:6.2f}" for value in values))
    for role, rows in snapshots.items():
        print(f"{role} median ({len(rows)} matched): " +
              " ".join(f"{median(column):.2f}" for column in zip(*rows)))
    return bool(snapshots)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="hilog filtered to one WineTong process")
    parser.add_argument("--trace", type=Path, help="save the decoded guest trace")
    args = parser.parse_args()
    log = args.log.read_text()
    trace = read_trace(log)
    if args.trace:
        args.trace.write_text(trace)
    print("ms: move→expose, expose→first, expose→last, "
          "first[queued running blocked unknown], last[queued running blocked unknown]")
    if not summarize(log, trace):
        parser.exit(1, "no clock-aligned moves with matching X11 requests\n")


if __name__ == "__main__":
    main()
