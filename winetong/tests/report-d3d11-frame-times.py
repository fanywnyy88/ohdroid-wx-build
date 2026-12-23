#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
from pathlib import Path
import re
from statistics import median


PROFILES = (("venus-baseline", "plain"), ("venus", "plain"), ("venus", "query"))
CASES = {(bits, round_number, *profile) for bits in ("32", "64")
         for round_number in ("1", "2", "3") for profile in PROFILES}
METRICS = ("frame_p50_us", "frame_p95_us", "draw_p50_us", "draw_p95_us",
           "present_p50_us", "present_p95_us")
EVENT = re.compile(r"\bWINETONG_D3D11_PRESENT_(BENCH|START|STATISTICS|TIMINGS|RESULT|DONE)\s+(.*)")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def collect(log):
    cases = {}
    key = None
    done = False
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            match = EVENT.search(line)
            if not match:
                continue
            event, payload = match.groups()
            fields = dict(re.findall(r"(\w+)=(\S+)", payload))
            require(not done, f"unexpected {event} after completion")
            if event == "BENCH":
                key = tuple(fields[name] for name in ("bits", "round", "driver", "workload"))
                require(key in CASES and key not in cases, f"unexpected benchmark {key}")
                cases[key] = {}
            elif event == "DONE":
                require(fields.get("failures") == "0", "benchmark reported failed runs")
                done = True
            else:
                require(key is not None and event not in cases[key], f"unexpected {event} for {key}")
                cases[key][event] = fields
    require(done and cases.keys() == CASES, "incomplete benchmark matrix")
    return cases


def validate(key, events):
    wants_query = key[-1] == "query"
    start, timings, result = (events[name] for name in ("START", "TIMINGS", "RESULT"))
    require(start.get("actual") == "b000" and start.get("statistics") == str(int(wants_query)),
            f"unexpected feature level or query mode for {key}")
    require(("STATISTICS" in events) == wants_query, f"unexpected query evidence for {key}")
    if wants_query:
        query = events["STATISTICS"]
        require(query.get("hr") == "00000000" and query.get("match") == "1", f"query failed for {key}")
    require(result.get("status") == "0" and result.get("sync") == "1" and result.get("paced") == "0" and
            int(result["duration_ms"]) >= 30000 and int(result["frames"]) >= 120,
            f"insufficient presentation for {key}")
    values = tuple(int(timings[name]) for name in METRICS)
    require(all(0 <= first <= last for first, last in zip(values[::2], values[1::2])) and values[0] > 0,
            f"invalid frame timings for {key}")
    return (int(result["frames"]), int(result["duration_ms"]), *values)


def report(log):
    runs = {key: validate(key, events) for key, events in collect(log).items()}
    print(",".join(("bits", "round", "driver", "workload", "frames", "duration_ms", *METRICS)))
    for key, row in sorted(runs.items()):
        print(",".join(map(str, (*key, *row))))
    for bits in ("32", "64"):
        p95 = {profile: median(runs[(bits, str(i), *profile)][3] for i in range(1, 4))
               for profile in PROFILES}
        baseline, plain, query = (p95[profile] for profile in PROFILES)
        print(f"{bits}-bit median frame p95 {baseline / 1000:.3f} ms baseline, "
              f"{plain / 1000:.3f} ms candidate ({plain / baseline - 1:+.1%}), "
              f"{query / 1000:.3f} ms with query ({query / plain - 1:+.1%} from candidate)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Verify and summarize the 30-second D3D11 frame-time matrix.")
    parser.add_argument("log", type=Path, help="Hilog for one validated WineTong engine")
    try:
        report(parser.parse_args().log)
    except (KeyError, OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")
