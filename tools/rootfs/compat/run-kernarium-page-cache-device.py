#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run Kernarium's page cache workload against the signed OHOS diagnostic app."""

import argparse
import importlib.util
import io
import re
import shlex
import subprocess
import sys
import tarfile
import tempfile
import time
import uuid
from pathlib import Path

sys.dont_write_bytecode = True
REPO = Path(__file__).resolve().parents[3]
BUNDLE = "app.hackeris.umlminimal"
ABILITY = f"aa start -b {BUNDLE} -a EntryAbility"
SUITE = "tests/integration/kernel/run_guest_page_cache_trim.py"


class HarmonyGuest:
    def __init__(self, hdc, target, log):
        self.hdc = [hdc, "-t", target, "shell"]
        self.log = log
        self.pid = self.remote(f"pidof {BUNDLE}").strip()
        if not re.fullmatch(r"[1-9][0-9]*", self.pid):
            raise RuntimeError("start the installed Ubuntu diagnostic app before running this test")
        self.history = dict()
        self.fixture = f"/usr/local/uml-trim-{uuid.uuid4().hex[:10]}-fixture"
        self.stopped = False

    def remote(self, command):
        return subprocess.check_output([*self.hdc, command], text=True, timeout=30)

    def want(self, key, value):
        self.remote(f"{ABILITY} --ps {key} {shlex.quote(value)}")

    def update_log(self):
        output = self.remote(f"hilog -x -P {self.pid} -T UMLConsole,UMLShell")
        self.history.update(dict.fromkeys(output.splitlines()))
        self.log.write_text("\n".join(self.history) + "\n")

    def wait(self, find, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.update_log()
            matched = find()
            if matched is not None:
                return matched
            if self.remote(f"pidof {BUNDLE}").strip() != self.pid:
                raise RuntimeError(f"diagnostic app exited, see {self.log}")
            time.sleep(0.5)
        raise TimeoutError(f"diagnostic app did not respond within {seconds}s, see {self.log}")

    def output(self):
        return "\n".join(self.history)

    def __enter__(self):
        return self

    def boot_to_shell(self, seconds):
        self.wait(lambda: re.search(r"UMLConsole: UML_UBUNTU_SYSTEM_READY$", self.output(), re.M), seconds)
        if not re.search(r"UMLConsole: Memory: \d+K/2097152K available", self.output()):
            raise RuntimeError("expected a 2 GiB guest")
        if not re.search(r"UMLConsole: UML free-page reporting returns free guest memory", self.output()):
            raise RuntimeError("guest free-page reporting did not register")
        self.check_command(
            'test "$(cat /sys/devices/system/cpu/online)" = 0-1 && '
            'test "$(cat /sys/block/ubda/size)" -ge 4194304',
            30,
        )
        # The Ubuntu diagnostic image has few files over 8 MiB. Provide a
        # dense file on the guest filesystem for the original fragmented pass.
        self.check_command(
            f"dd if=/dev/zero of={self.fixture} bs=1M count=320 conv=fsync status=none && "
            "sync && echo 3 > /proc/sys/vm/drop_caches",
            120,
        )

    def check_command(self, command, seconds):
        nonce = uuid.uuid4().hex[:10]
        begin, end = f"UML_TRIM_BEGIN={nonce}", f"UML_TRIM_END={nonce}"
        self.want("umlInput", f'printf "\\n{begin}\\n"; ( {command} ); printf "\\n{end},%s\\n" "$?"')
        pattern = re.compile(rf"^UMLConsole: {begin}\n(.*?)^UMLConsole: {end},(\d+)$", re.M | re.S)

        def find():
            console = "\n".join(
                line[line.index("UMLConsole: ") :]
                for line in self.history
                if "UMLConsole: " in line
            )
            return pattern.search(console)

        match = self.wait(find, seconds)
        output = "\n".join(line.removeprefix("UMLConsole: ") for line in match[1].splitlines())
        if int(match[2]):
            raise RuntimeError(f"guest command exited {match[2]}: {command}\n{output}")
        return output

    def request(self, command):
        self.update_log()
        start = len(self.history)
        self.want("umlControl", command)
        pattern = re.compile(rf"UMLShell: trim_result action={re.escape(command)} result=(-?\d+) reply=(.*)$")
        reply = self.wait(
            lambda: next(filter(None, map(pattern.search, list(self.history)[start:])), None),
            65,
        )
        return int(reply[1]), reply[2]

    def accepted(self, command):
        error, reply = self.request(command)
        if error:
            raise RuntimeError(f"management console refused {command}: {error} {reply}")
        return reply

    def stop_worker(self, seconds):
        if self.stopped:
            return True
        self.want("umlControl", "abort")
        self.wait(
            lambda: re.search(r"UMLShell: worker_result .*verify=0 errno=0 imports=122 entry=2 shutdown=0$",
                              self.output(), re.M),
            seconds,
        )
        self.stopped = True

    def shutdown(self, seconds):
        # Satisfy the upstream transport contract with a worker abort.
        self.check_command(f"rm -f {self.fixture}", 30)
        self.stop_worker(seconds)
        return True

    def __exit__(self, error_type, error, traceback):
        if not self.stopped:
            try:
                self.stop_worker(30)
            except (RuntimeError, TimeoutError, subprocess.SubprocessError):
                if error is None:
                    raise


def load_suite(checkout, directory):
    revision = (REPO / "kernel/mainline-6.18/kernarium.rev").read_text().strip()
    files = subprocess.check_output(["git", "-C", checkout, "archive", revision, SUITE, "tests/integration/support"])
    with tarfile.open(fileobj=io.BytesIO(files), mode="r:") as archive:
        archive.extractall(directory, filter="data")
    spec = importlib.util.spec_from_file_location("kernarium_page_cache_trim", directory / SUITE)
    suite = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(suite)
    return suite


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("hdc")
    parser.add_argument("target")
    parser.add_argument("kernarium")
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    args.log.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as temp:
        suite = load_suite(args.kernarium, Path(temp))
        guest = HarmonyGuest(args.hdc, args.target, args.log)
        suite.Guest = lambda *_, **__: guest
        suite.ManagementConsole = lambda *_, **__: guest
        suite.run(None, None, "gadgets", Path(temp))


if __name__ == "__main__":
    main()
