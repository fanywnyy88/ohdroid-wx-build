#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import os
from pathlib import Path
import time


cpu_root = Path("/sys/devices/system/cpu")
online = cpu_root / "online"
cpu1 = cpu_root / "cpu1/online"


def expect_online(cpus: str) -> None:
    observed = online.read_text().strip()
    if observed != cpus:
        raise RuntimeError(f"expected online CPUs {cpus}, found {observed}")


def cpu1_ticks() -> int:
    for line in Path("/proc/interrupts").read_text().splitlines():
        fields = line.split()
        if fields[-2:] == ["hr", "timer"]:
            return int(fields[2])
    raise RuntimeError("missing high-resolution timer IRQ counters")


def main() -> None:
    expect_online("0-3")
    if (cpu_root / "cpu0/online").exists():
        raise RuntimeError("the console-owning boot CPU is hotpluggable")

    os.sched_setaffinity(0, {0})
    try:
        for cycle in range(1, 6):
            cpu1.write_text("0\n")
            expect_online("0,2-3")
            cpu1.write_text("1\n")
            expect_online("0-3")

            os.sched_setaffinity(0, {1})
            before = cpu1_ticks()
            for _ in range(3):
                time.sleep(0.01)
            ticks = cpu1_ticks() - before
            os.sched_setaffinity(0, {0})
            if ticks < 3:
                raise RuntimeError(f"CPU 1 delivered only {ticks} timer IRQs after cycle {cycle}")
            print(f"UML_CPU_HOTPLUG_CYCLE={cycle},cpu1_timer_irqs={ticks}", flush=True)
    finally:
        if cpu1.read_text().strip() == "0":
            cpu1.write_text("1\n")

    expect_online("0-3")
    print("HOTPLUG_OK", flush=True)


if __name__ == "__main__":
    main()
