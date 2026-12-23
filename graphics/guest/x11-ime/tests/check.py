#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

if len(sys.argv) != 3:
    sys.exit(f"usage: {sys.argv[0]} XIM_SERVER XIM_TEST_CLIENT")

MAGIC = 0x55494D32
SUBSCRIBE, FOCUS, AUTO, COMMIT, BACKSPACE = range(1, 6)


def packet(op, context=0, payload=b""):
    return struct.pack("!4I", MAGIC, op, context, len(payload)) + payload


def snapshot(stream, op):
    message = stream.recv(16, socket.MSG_WAITALL)
    magic, seen, context, size = struct.unpack("!4I", message)
    assert (magic, seen, size) == (MAGIC, op, 0), (magic, seen, size)
    return context


with tempfile.TemporaryDirectory(prefix="uml-ime-test-") as directory:
    with subprocess.Popen(["Xvfb", "-displayfd", "1", "-screen", "0", "640x480x24"],
                          stdout=subprocess.PIPE) as xvfb:
        server = receiver = None
        try:
            display = ":" + xvfb.stdout.readline().decode().strip()
            path = str(Path(directory) / "ime")
            env = dict(os.environ, DISPLAY=display, XMODIFIERS="@im=uml-host", LC_ALL="C.UTF-8")
            args = [sys.argv[1], "--local-socket", path]
            with socket.socket(socket.AF_INET) as reservation:
                reservation.bind(("127.0.0.1", 0))
                port = reservation.getsockname()[1]

            def start(extra):
                process = subprocess.Popen(args + extra, env=env)
                deadline = time.monotonic() + 3
                while not Path(path).is_socket():
                    if process.poll() is not None or time.monotonic() > deadline:
                        process.terminate()
                        process.wait()
                        raise RuntimeError("XIM bridge did not start")
                    time.sleep(.02)
                return process

            server = start([])

            def connect():
                stream = socket.socket(socket.AF_UNIX)
                stream.settimeout(3)
                stream.connect(path)
                stream.sendall(packet(SUBSCRIBE))
                return stream

            with connect() as stream:
                assert snapshot(stream, FOCUS) == 0
                assert not select.select([stream], [], [], .15)[0]
                receiver = subprocess.Popen([sys.argv[2]], env=env,
                                            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
                assert select.select([receiver.stdout], [], [], 2)[0]
                assert receiver.stdout.readline() == b"ready\n"
                context = snapshot(stream, AUTO)
                assert context > 0
                stream.sendall(packet(COMMIT, context, b"echo bad\n"))
                stream.sendall(packet(COMMIT, context, b"\x80"))
                msg = "系统输入法 ABC 123".encode()
                edit = packet(COMMIT, context, msg)
                stream.sendall(edit[:8])
                stream.sendall(edit[8:])
                assert select.select([receiver.stdout], [], [], 2)[0]
                assert receiver.stdout.readline() == msg + b"\n"
                stream.sendall(packet(BACKSPACE, context, b"\x01"))
                assert select.select([receiver.stdout], [], [], 2)[0]
                assert receiver.stdout.readline() == b"BackSpace\n"
                assert not select.select([receiver.stdout], [], [], .15)[0]

                receiver.stdin.write(b"u")
                receiver.stdin.flush()
                assert snapshot(stream, FOCUS) == 0
                stream.sendall(edit)
                receiver.stdin.write(b"f")
                receiver.stdin.flush()
                new_context = snapshot(stream, AUTO)
                assert new_context not in (0, context)
                stream.sendall(edit)
                stream.sendall(packet(BACKSPACE, context, b"\x01"))
                assert not select.select([receiver.stdout], [], [], .15)[0]
                with connect() as reconnected:
                    assert snapshot(reconnected, AUTO) == new_context
                    assert stream.recv(1) == b""
                    assert not select.select([reconnected], [], [], 1.1)[0]
                    reconnected.sendall(packet(COMMIT, new_context, msg))
                    assert select.select([receiver.stdout], [], [], 2)[0]
                    assert receiver.stdout.readline() == msg + b"\n"
            print("XIM: pushed focus/blur, exact UTF-8 and editing keys, rejects stale edits, idle reconnects")

            receiver.terminate()
            receiver.wait()
            server.terminate()
            server.wait()
            Path(path).unlink(missing_ok=True)
            server = start(["--editor-port", str(port)])
            with connect() as stream:
                assert snapshot(stream, FOCUS) == 0
                receiver = subprocess.Popen([sys.argv[2]], env=env,
                                            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
                assert select.select([receiver.stdout], [], [], 2)[0]
                assert receiver.stdout.readline() == b"ready\n"
                manual = snapshot(stream, FOCUS)
                assert manual > 0
                with socket.create_connection(("127.0.0.1", port), timeout=2) as source:
                    source.sendall(b"\x01")
                    automatic = snapshot(stream, AUTO)
                    assert automatic not in (0, manual)
                    source.sendall(b"\x01")
                    assert snapshot(stream, AUTO) not in (0, automatic)
                    source.sendall(b"\x00")
                    assert snapshot(stream, FOCUS) not in (0, automatic)
                    source.sendall(b"\x01")
                    assert snapshot(stream, AUTO) > 0
                assert snapshot(stream, FOCUS) > 0
            print("Editor source: only a reported editor allows automatic keyboard, including within one XIC")
        finally:
            for process in [receiver, server, xvfb]:
                if process and process.poll() is None:
                    process.terminate()
                    process.wait()
