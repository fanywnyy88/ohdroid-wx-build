#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Summarize gpu-stack-probe JSONL output.

The probe writes raw per-phase samples. This script is the only place that
turns them into milliseconds, per-draw cost and a bottleneck label, so the
thresholds can change without rerunning the probe on the device.

Usage:
    python3 winetong/tests/gpu-stack-report.py RESULT.jsonl [RESULT2.jsonl ...]
    python3 winetong/tests/gpu-stack-report.py --dir RESULTS_DIR
    python3 winetong/tests/gpu-stack-report.py --self-test

Exit status: 0 when every input parsed, 1 when a file has no done line or an
error record. A missing optional phase is reported as absent, not as failure.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

PHASE_ORDER = ("clear-vsync0", "clear-vsync1", "draws-1", "draws-10", "draws-100",
               "draws-1000", "upload")


def load(path: Path) -> dict:
    state = {"path": path, "device": None, "phases": {}, "compile": {},
             "compile_setup": None, "done": None, "error": None}
    with path.open(encoding="utf-8", errors="replace") as stream:
        for number, line in enumerate(stream, 1):
            line = line.strip()
            if not line:
                continue
            try:
                record = json.loads(line)
            except json.JSONDecodeError as error:
                raise ValueError(f"{path}:{number}: {error}") from error
            event = record.get("event")
            if event == "device":
                state["device"] = record
            elif event == "phase":
                state["phases"][record["name"]] = record
            elif event == "compile":
                state["compile"][record["pass"]] = record
            elif event == "compile_setup":
                state["compile_setup"] = record
            elif event == "done":
                state["done"] = record
            elif event == "error":
                state["error"] = record
    return state


def ms(value: float) -> str:
    return f"{value / 1000.0:.3f}"


def phase_line(record: dict) -> str:
    return (f"{record['name']:<14} {record['frames']:>7} {record['fps']:>7.1f} "
            f"{ms(record['frame_p50_us']):>8} {ms(record['frame_p95_us']):>8} "
            f"{ms(record['draw_p50_us']):>8} {ms(record['draw_p95_us']):>8} "
            f"{ms(record['present_p50_us']):>8} {ms(record['present_p95_us']):>8} "
            f"{ms(record['gpu_p50_us']):>8} {ms(record['gpu_p95_us']):>8} "
            f"{record.get('gpu_time_ms', 0.0):>8.3f}")


def per_draw(phases: dict) -> str | None:
    draws = sorted((record for name, record in phases.items()
                    if name.startswith("draws-") and record.get("draws", 0) > 0),
                   key=lambda record: record["draws"])
    if len(draws) < 2:
        return None
    low, high = draws[0], draws[-1]
    if high["draws"] == low["draws"]:
        return None
    slope = (high["draw_p50_us"] - low["draw_p50_us"]) / (high["draws"] - low["draws"])
    slope95 = (high["draw_p95_us"] - low["draw_p95_us"]) / (high["draws"] - low["draws"])
    return (f"per-draw CPU {slope:.3f} us/draw (p95 {slope95:.3f}) "
            f"from draws-{low['draws']} to draws-{high['draws']}")


def verdict(record: dict) -> str:
    frame = record.get("frame_p50_us", 0)
    if not frame:
        return "no samples"
    present = record.get("present_p50_us", 0) / frame
    draw = record.get("draw_p50_us", 0) / frame
    labels = []
    if present >= 0.5:
        labels.append(f"present-bound {present:.0%}")
    if draw >= 0.5:
        labels.append(f"cpu-bound {draw:.0%}")
    if not labels:
        labels.append(f"cpu {draw:.0%}/present {present:.0%}")
    gpu_p95 = record.get("gpu_p95_us", 0)
    frame_p95 = record.get("frame_p95_us", 0)
    if frame_p95 and gpu_p95 >= frame_p95 * 0.5:
        labels.append(f"gpu-lag {gpu_p95 / frame_p95:.0%}")
    return ", ".join(labels)


def summarize(state: dict) -> None:
    path = state["path"]
    device = state["device"] or {}
    print(f"== {path} ==")
    print(f"   tag={device.get('tag', '?')} arch={device.get('arch', '?')} "
          f"adapter={device.get('adapter', '?')} d3d11={device.get('d3d11_version', '?')} "
          f"screen={device.get('screen', '?')} processors={device.get('processors', '?')}")
    if state["error"]:
        print(f"   ERROR: {state['error']}")
    if not state["phases"] and not state["compile"]:
        print("   no phase records")
        return
    print(f"   {'phase':<14} {'frames':>7} {'fps':>7} "
          f"{'frame50':>8} {'frame95':>8} {'draw50':>8} {'draw95':>8} "
          f"{'pres50':>8} {'pres95':>8} {'gpu50':>8} {'gpu95':>8} {'gpu-ms':>8}")
    for name in list(PHASE_ORDER) + sorted(set(state["phases"]) - set(PHASE_ORDER)):
        record = state["phases"].get(name)
        if record:
            print("   " + phase_line(record))
    for name, record in sorted(state["phases"].items()):
        print(f"   {name}: {verdict(record)}")
    slope = per_draw(state["phases"])
    if slope:
        print(f"   {slope}")
    if state["compile_setup"]:
        print(f"   compile setup: {state['compile_setup']['count']} shaders "
              f"{state['compile_setup']['duration_ms']} ms (D3DCompile, untimed)")
    for name in ("cold", "warm"):
        record = state["compile"].get(name)
        if record:
            print(f"   compile {name}: n={record['count']} p50={record['p50_ms']:.3f} ms "
                  f"p95={record['p95_ms']:.3f} max={record['max_ms']:.3f}")
    done = state["done"]
    print(f"   done: {'missing' if not done else 'failures=' + str(done.get('failures', '?'))}")


SELF_TEST = """\
{"event":"device","schema":1,"tag":"test","arch":"x86_64","adapter":"Virtio-GPU Venus","d3d11_version":"2.6.2","screen":"2800x1840","processors":8}
{"event":"phase","name":"clear-vsync0","draws":0,"vsync":0,"frames":100,"fps":20.0,"duration_ms":5000,"frame_p50_us":50000,"frame_p95_us":60000,"draw_p50_us":1000,"draw_p95_us":2000,"present_p50_us":40000,"present_p95_us":50000,"upload_p50_us":0,"upload_p95_us":0,"gpu_p50_us":8000,"gpu_p95_us":9000}
{"event":"phase","name":"draws-10","draws":10,"vsync":0,"frames":100,"fps":20.0,"duration_ms":5000,"frame_p50_us":50000,"frame_p95_us":60000,"draw_p50_us":3000,"draw_p95_us":4000,"present_p50_us":10000,"present_p95_us":12000,"upload_p50_us":0,"upload_p95_us":0,"gpu_p50_us":8000,"gpu_p95_us":9000}
{"event":"phase","name":"draws-1000","draws":1000,"vsync":0,"frames":100,"fps":20.0,"duration_ms":5000,"frame_p50_us":50000,"frame_p95_us":60000,"draw_p50_us":21000,"draw_p95_us":25000,"present_p50_us":10000,"present_p95_us":12000,"upload_p50_us":0,"upload_p95_us":0,"gpu_p50_us":8000,"gpu_p95_us":9000}
{"event":"compile","pass":"cold","count":2,"p50_ms":12.0,"p95_ms":20.0,"max_ms":21.0}
{"event":"done","failures":0,"tag":"test"}
"""


def self_test() -> int:
    state = {"path": Path("<self-test>"), "device": None, "phases": {}, "compile": {},
             "compile_setup": None, "done": None, "error": None}
    for line in SELF_TEST.splitlines():
        record = json.loads(line)
        event = record.get("event")
        if event == "device":
            state["device"] = record
        elif event == "phase":
            state["phases"][record["name"]] = record
        elif event == "compile":
            state["compile"][record["pass"]] = record
        elif event == "done":
            state["done"] = record
    slope = per_draw(state["phases"])
    assert slope is not None and "18.182 us/draw" in slope, slope
    assert verdict(state["phases"]["clear-vsync0"]).startswith("present-bound"), \
        verdict(state["phases"]["clear-vsync0"])
    assert state["done"]["failures"] == 0
    print("SELF TEST PASS")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", type=Path, help="probe JSONL files")
    parser.add_argument("--dir", type=Path, help="directory containing *.jsonl")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    paths = list(args.paths)
    if args.dir:
        paths.extend(sorted(args.dir.glob("*.jsonl")))
    if not paths:
        parser.error("no JSONL files given")
    status = 0
    for path in paths:
        try:
            state = load(path)
        except (OSError, ValueError) as error:
            print(f"{path}: {error}", file=sys.stderr)
            status = 1
            continue
        summarize(state)
        if not state["done"] or state["error"] or state["done"].get("failures"):
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
