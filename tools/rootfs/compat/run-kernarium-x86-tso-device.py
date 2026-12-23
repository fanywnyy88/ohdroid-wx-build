#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
from importlib import import_module
from pathlib import Path
import re
import shlex
import subprocess
import sys
import time


BUNDLE = "app.hackeris.umlminimal"
ABILITY = f"aa start -b {BUNDLE} -a EntryAbility"
ROUNDS = 1_000_000
RECORD = re.compile(r"/UML(?:Console|Shell|X86): (.*)$")


def read_records(log: Path) -> list[str]:
    return [match[1] for line in log.read_text(errors="replace").splitlines()
            if (match := RECORD.search(line)) is not None]


def wait_for(log: Path, capture: subprocess.Popen, marker: re.Pattern, seconds: int) -> list[str]:
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        records = read_records(log)
        if any(marker.fullmatch(line) for line in records):
            return records
        if capture.poll() is not None:
            raise RuntimeError(f"hilog capture exited before {marker.pattern}. See {log}")
        time.sleep(2)
    raise RuntimeError(f"timed out waiting for {marker.pattern}. See {log}")


def check_case(upstream, records: list[str], abi: str, case: str, trace: Path) -> tuple[int, list[str]]:
    header = [match for line in records if (match := upstream.RANGE.fullmatch(line))]
    if len(header) != 1 or header[0][1] != abi:
        raise RuntimeError(f"{abi} {case}: missing or incorrect probe address range")
    phases = range(1, upstream.PHASES + 1) if case.endswith("-cycle") else (0,)
    expected = {(phase, test) for phase in phases for test in upstream.TESTS[case]}
    observed = set()
    failures = []
    for line in records:
        match = upstream.RESULT.fullmatch(line)
        if not match:
            continue
        result_abi, scenario, phase, test, rounds, kind, count = match.groups()
        key = (int(phase or 0), test)
        expected_kind = "allowed" if test == "sb" else "forbidden"
        if (result_abi != abi or scenario != case or int(rounds) != ROUNDS or
                key in observed or key not in expected or kind != expected_kind):
            raise RuntimeError(f"unexpected result line: {line}")
        observed.add(key)
        if kind == "forbidden" and int(count):
            failures.append(line)
    if observed != expected:
        raise RuntimeError(f"{abi} {case}: missing results for {sorted(expected - observed)}")

    trace.write_text("".join(f"{line}\n" for line in records if line.startswith("uml-x86 ")))
    if case.endswith("-cycle"):
        low, high, clone, share, unshare = (int(value, 16) for value in header[0].groups()[1:])
        hits = [entry for entry in upstream.logged(trace) if low <= entry.rip < high]
        start = clone if case == "thread-cycle" else share
        failures.extend(upstream.check_cycle(case, hits, "gadgets", start, unshare))
    return len(observed), failures


def main() -> None:
    parser = argparse.ArgumentParser(description="Run the pinned Kernarium x86 TSO matrix on OHOS")
    parser.add_argument("hdc")
    parser.add_argument("target")
    parser.add_argument("prepared", type=Path)
    parser.add_argument("log_dir", type=Path)
    args = parser.parse_args()
    revision = Path(__file__).resolve().parents[3] / "kernel/mainline-6.18/kernarium.rev"
    if (args.prepared / "kernarium.rev").read_text().strip() != revision.read_text().strip():
        parser.error("test payloads must match the locked Kernarium revision")
    tests = (args.prepared / "sources/tests/integration").resolve()
    sys.dont_write_bytecode = True
    sys.path[:0] = [str(tests / name) for name in ("x86_64", "support")]
    upstream = import_module("run_guest_x86_64_tso_litmus")

    def remote(command: str) -> str:
        return subprocess.run([args.hdc, "-t", args.target, "shell", command], check=True,
                              capture_output=True, text=True, timeout=30).stdout.strip()

    args.log_dir.mkdir()
    log = args.log_dir / "hilog.log"
    remote(f"aa force-stop {BUNDLE}")
    remote(f"{ABILITY} --ps umlShell boot")
    pid = remote(f"pidof {BUNDLE}")
    if not re.fullmatch(r"[1-9][0-9]*", pid):
        raise RuntimeError("could not identify the running diagnostic app")
    failures = []
    passed_rows = 0
    with log.open("wb") as output:
        capture = subprocess.Popen([args.hdc, "-t", args.target, "shell",
                                    f"hilog -P {pid} -T UMLConsole,UMLShell,UMLX86"],
                                   stdout=output, stderr=subprocess.STDOUT)
        try:
            boot = wait_for(log, capture, re.compile("UML_X86_TSO_READY"), 60)
            if ("UML_KERNARIUM_ABI_ENV=x86_64,0-3" not in boot or
                    "UML_X86_LINUX_ABI=pass" not in boot):
                raise RuntimeError("expected the 4-vCPU x86 probe and a passing int80 result")
            for probe, (abi, _) in upstream.PROBES.items():
                for case in upstream.CASES:
                    command = shlex.quote(f"{probe} {case}")
                    print(f"START {abi} {case} ({ROUNDS:,} rounds per test)", flush=True)
                    remote(f"{ABILITY} --ps umlInput {command}")
                    label = f"{probe},{case}"
                    done = re.compile(rf"UML_X86_TSO_DONE={re.escape(label)},(\d+)")
                    records = wait_for(log, capture, done, 925)
                    start = records.index(f"UML_X86_TSO_BEGIN={label}")
                    stop = next(i for i in range(start + 1, len(records)) if done.fullmatch(records[i]))
                    status = int(done.fullmatch(records[stop])[1])
                    if status not in (0, 1):
                        raise RuntimeError(f"{abi} {case}: probe exited {status}. See {log}")
                    rows, problems = check_case(upstream, records[start + 1:stop], abi, case,
                                                args.log_dir / f"{abi}-{case}.mm-shared.log")
                    if status and not problems:
                        problems.append("probe exited 1 without a reported forbidden outcome")
                    if problems:
                        failures.extend(f"{abi} {case}: {problem}" for problem in problems)
                    else:
                        passed_rows += rows
                    print(f"{'FAIL' if problems else 'PASS'} {abi} {case} rows={rows}", flush=True)
            remote(f"{ABILITY} --ps umlControl abort")
            wait_for(log, capture, re.compile(r"worker_result .*verify=0 errno=0 .*entry=2 shutdown=0"), 30)
        finally:
            capture.terminate()
            try:
                capture.wait(timeout=5)
            except subprocess.TimeoutExpired:
                capture.kill()
                capture.wait()

    for problem in failures:
        print(f"FAIL {problem}", file=sys.stderr)
    if failures:
        raise SystemExit(1)
    print(f"PASS x86 TSO matrix rows={passed_rows}")


if __name__ == "__main__":
    main()
