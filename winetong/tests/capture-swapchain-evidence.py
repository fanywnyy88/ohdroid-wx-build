#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import os
from pathlib import Path
import re
import subprocess
import time


APIS = ("d3d9", "d3d10.0", "d3d10.1", "d3d11.0")
CASES = {(bits, api) for bits in ("32", "64") for api in APIS}
PHASES = {
    "window": ("640x400", "0", "3279ab"),
    "resized": ("800x480", "0", "a25423"),
    "fullscreen": ("1024x768", "1", "268c53"),
    "restored": ("640x400", "0", "7350a4"),
}
PHASE_ORDER = tuple(PHASES)
ANSI = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
MARKER = re.compile(r"\bWINETONG_SWAPCHAIN_(\w+)\s*(.*)")


def require(condition, message):
    if not condition:
        raise ValueError(message)


class Run:
    def __init__(self, engine):
        self.engine = engine
        self.boot = False
        self.case = None
        self.durations = {}
        self.done = False
        self.pending = None

    def feed(self, line):
        line = ANSI.sub("", line).strip()
        if "UML_X86_ENGINE=" in line:
            require(line.endswith(f"UML_X86_ENGINE={self.engine}"), "unexpected execution engine")
            self.boot = True
        if self.case:
            self.dxvk |= bool(re.search(r"\bDXVK:\s+v2\.6\.2$", line))
            self.adapter |= "Virtio-GPU Venus (Maleoon 920)" in line
        match = MARKER.search(line)
        if not match:
            return
        event, payload = match.groups()
        fields = dict(re.findall(r"(\w+)=(\S+)", payload))
        if event == "CASE":
            key = (fields["bits"], fields["api"])
            require(self.boot and self.case is None and key in CASES - self.durations.keys(),
                    f"unexpected case {key}")
            self.case = key
            self.phase = None
            self.phases = {}
            self.dxvk = self.adapter = self.exited = False
        elif event == "DONE":
            require(fields.get("failures") == "0" and self.case is None and self.durations.keys() == CASES,
                    "incomplete or unsuccessful swapchain matrix")
            self.done = True
        elif event == "ERROR":
            raise ValueError(f"swapchain probe failed: {payload}")
        elif event in ("PHASE", "PIXEL", "PHASE_DONE"):
            phase = fields["phase"]
            extent, fullscreen, color = PHASES[phase]
            require(self.case is not None, f"orphan {event} for {phase}")
            if event == "PHASE":
                require(self.phase is None and len(self.phases) < len(PHASES) and
                        phase == PHASE_ORDER[len(self.phases)] and
                        (fields["extent"], fields["fullscreen"]) == (extent, fullscreen),
                        f"wrong mode for {self.case} {phase}")
                self.phase = phase
                self.pixel = False
            else:
                require(self.phase == phase, f"unexpected {event} for {phase}")
                if event == "PIXEL":
                    require(fields["actual"] == fields["expected"] == color, f"pixel mismatch for {self.case} {phase}")
                    self.pixel = True
                    self.pending = (*self.case, phase)
                else:
                    elapsed = int(fields["elapsed_ms"])
                    require(self.pixel and int(fields["frames"]) >= 30 and elapsed >= 8000,
                            f"insufficient presentation for {self.case} {phase}")
                    self.phases[phase] = elapsed
                    self.phase = self.pending = None
        elif event in ("RESULT", "CASE_DONE"):
            key = (fields["bits"], fields["api"])
            require(key == self.case and fields["status"] == "0", f"failed {event} for {key}")
            if event == "RESULT":
                self.exited = True
            else:
                require(self.exited and self.dxvk and self.adapter and self.phases.keys() == PHASES.keys(),
                        f"incomplete runtime, exit, or phase evidence for {key}")
                self.durations[key] = sum(self.phases.values())
                self.case = None


def jpeg(path):
    with path.open("rb") as image:
        if image.read(3) != b"\xff\xd8\xff":
            return False
        image.seek(-2, os.SEEK_END)
        return image.read(2) == b"\xff\xd9"


def shot_path(output, key):
    return output / ("-".join(key) + ".jpeg")


def capture(device, path, delay):
    remote = f"/data/local/tmp/wt-swapchain-{os.getpid()}-{path.name}"
    incomplete = path.with_suffix(".part")
    try:
        time.sleep(delay)
        subprocess.run([*device, "shell", "snapshot_display", "-f", remote], check=True, timeout=5)
        subprocess.run([*device, "file", "recv", remote, str(incomplete)], check=True, timeout=5)
        require(jpeg(incomplete), f"invalid screenshot {incomplete}")
    finally:
        subprocess.run([*device, "shell", "rm", remote], check=False, timeout=3)
    return incomplete


def main(args):
    device = None
    if args.target:
        device = [args.hdc, "-t", args.target]
        device_type = subprocess.check_output(
            [*device, "shell", "param", "get", "const.product.devicetype"], text=True, timeout=8
        ).strip()
        require(device_type == "tablet", f"expected tablet, got {device_type!r}")
        args.images.mkdir(parents=True)

    run = Run(args.engine)
    deadline = time.monotonic() + args.timeout
    with args.log.open(encoding="utf-8", errors="replace") as log:
        while not run.done:
            for line in log:
                run.feed(line)
            if device and run.pending:
                key = run.pending
                path = shot_path(args.images, key)
                if not path.exists():
                    incomplete = capture(device, path, args.capture_delay)
                    for line in log:
                        run.feed(line)
                    require(run.pending == key, f"phase changed before screenshot transfer completed: {key}")
                    incomplete.rename(path)
            if not run.done:
                require(device and time.monotonic() < deadline, "swapchain matrix did not finish")
                time.sleep(0.15)

    for (bits, api), duration in sorted(run.durations.items()):
        for phase in PHASES:
            path = shot_path(args.images, (bits, api, phase))
            require(jpeg(path), f"invalid screenshot {path}")
        print(f"{args.engine} {bits}-bit {api} {duration / 1000:.3f}s 4 screenshots")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Collect Pad swapchain screenshots and verify the session log.")
    parser.add_argument("engine", choices=("gadget", "fex"))
    parser.add_argument("log", type=Path, help="Hilog filtered to this WineTong process")
    parser.add_argument("images", type=Path, help="screenshot directory, new when --target is supplied")
    parser.add_argument("--target", help="explicit hdc Pad target for live capture, omitted for offline review")
    parser.add_argument("--hdc", default="hdc", help="path to the hdc executable")
    parser.add_argument("--timeout", type=int, default=600, help="live capture deadline in seconds")
    parser.add_argument("--capture-delay", type=float, default=0.5,
                        help="seconds after the guest pixel marker before taking a live screenshot (default: 0.5)")
    args = parser.parse_args()
    if not 0 <= args.capture_delay < 8:
        parser.error("--capture-delay must be at least 0 and less than the 8-second phase duration")
    try:
        main(args)
    except (KeyError, OSError, subprocess.SubprocessError, ValueError) as error:
        parser.exit(1, f"{error}\n")
