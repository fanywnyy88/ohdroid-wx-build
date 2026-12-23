#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Minimal ADB client for the Ohdroid guest, which is reachable over TCP.

usage: padb.py HOST PORT shell COMMAND [ARG...]    # streams output until exit
       padb.py HOST PORT shell -t SECONDS COMMAND  # kill the stream after SECONDS
       padb.py HOST PORT push LOCAL REMOTE         # sync SEND to the guest

The build host is aarch64 and Google's platform-tools ships no arm64 adb, so
this speaks the ADB wire protocol directly: CNXN, OPEN, WRTE, OKAY, CLSE. It
advertises no features, so `shell:` runs in raw mode (stdout and stderr
merged, no exit-status framing). The guest must not require authorization:
start the app with `--ps env.OHDROID_ADB 1` (adbd then listens on TCP 5555
without the authorization prompt) and forward the host's loopback port with
`hdc -t <device> fport tcp:5555 tcp:5555`; see ohdroid/README.md.
"""
import os
import socket
import struct
import sys
import threading

CNXN, OKAY, CLSE, WRTE, OPEN, AUTH = 0x4E584E43, 0x59414B4F, 0x45534C43, 0x45545257, 0x4E45504F, 0x48545541
MAXDATA = 256 * 1024


def packet(cmd, arg0, arg1, payload=b""):
    header = struct.pack("<6I", cmd, arg0, arg1, len(payload), sum(payload) & 0xFFFFFFFF, cmd ^ 0xFFFFFFFF)
    return header + payload


def recv_exact(sock, count):
    data = b""
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise EOFError("device closed the connection")
        data += chunk
    return data


def recv_packet(sock):
    cmd, arg0, arg1, length, _checksum, magic = struct.unpack("<6I", recv_exact(sock, 24))
    if magic != cmd ^ 0xFFFFFFFF:
        raise RuntimeError("bad packet magic 0x%08x" % cmd)
    payload = recv_exact(sock, length) if length else b""
    return cmd, arg0, arg1, payload


class Device:
    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), timeout=20)
        self.sock.settimeout(None)
        self.maxdata = 4096
        self.local_id = 0
        self.sock.sendall(packet(CNXN, 0x01000001, MAXDATA, b"host::"))
        while True:
            cmd, arg0, arg1, payload = recv_packet(self.sock)
            if cmd == CNXN:
                self.maxdata = max(4096, min(arg1, 1024 * 1024))
                sys.stderr.write("device: %s\n" % payload[24:].decode(errors="replace"))
                return
            if cmd == AUTH:
                raise SystemExit("device requires authorization; boot it with env.OHDROID_ADB=1")

    def open(self, destination):
        self.local_id += 1
        local = self.local_id
        self.sock.sendall(packet(OPEN, local, 0, destination))
        while True:
            cmd, arg0, arg1, payload = recv_packet(self.sock)
            if cmd == OKAY and arg1 == local:
                return local, arg0
            if cmd == CLSE and arg1 == local:
                raise SystemExit("device refused %r" % destination)

    def stream(self, local, remote, output):
        """Copy WRTE payloads to output until the device closes the stream."""
        while True:
            cmd, arg0, arg1, payload = recv_packet(self.sock)
            if cmd == WRTE and arg1 == local:
                self.sock.sendall(packet(OKAY, arg1, arg0))
                output.write(payload)
                output.flush()
            elif cmd == CLSE and arg1 == local:
                self.sock.sendall(packet(CLSE, arg1, arg0))
                return

    def close(self, local, remote):
        try:
            self.sock.sendall(packet(CLSE, local, remote))
        except OSError:
            pass

    def push(self, path, mode, source):
        """Run one sync:SEND. The request names the path and its mode in one
        string, "<path>,<mode decimal>", as the sync v1 service expects; the
        stream carries DATA frames and ends with a DONE that the service
        answers with OKAY or FAIL."""
        local, remote = self.open(b"sync:")
        spec = path.encode() + (",%u" % mode).encode()
        frames = [b"SEND" + struct.pack("<I", len(spec)) + spec]
        while True:
            chunk = source.read(self.maxdata - 8)
            if not chunk:
                break
            frames.append(b"DATA" + struct.pack("<I", len(chunk)) + chunk)
        frames.append(b"DONE" + struct.pack("<I", 0))
        reply = bytearray()
        for frame in frames:
            self.sock.sendall(packet(WRTE, local, remote, frame))
            while True:
                cmd, arg0, arg1, payload = recv_packet(self.sock)
                if cmd == OKAY and arg1 == local:
                    break
                if cmd == WRTE and arg1 == local:
                    self.sock.sendall(packet(OKAY, arg1, arg0))
                    reply += payload
                elif cmd == CLSE and arg1 == local:
                    raise SystemExit("device closed the stream during push")
        while len(reply) < 8:
            cmd, arg0, arg1, payload = recv_packet(self.sock)
            if cmd == WRTE and arg1 == local:
                self.sock.sendall(packet(OKAY, arg1, arg0))
                reply += payload
            elif cmd == CLSE and arg1 == local:
                break
        self.close(local, remote)
        if reply[:4] == b"OKAY":
            return
        if reply[:4] == b"FAIL":
            raise SystemExit("push failed: %s" % reply[8:].decode(errors="replace"))
        raise SystemExit("push failed: unexpected reply %r" % bytes(reply[:16]))


def main(argv):
    if len(argv) >= 6 and argv[3] == "push":
        device = Device(argv[1], int(argv[2]))
        with open(argv[4], "rb") as source:
            device.push(argv[5], 0o644, source)
        return 0
    if len(argv) < 5 or argv[3] != "shell":
        sys.stderr.write(__doc__)
        return 2
    host, port = argv[1], int(argv[2])
    rest = argv[4:]
    seconds = None
    if rest and rest[0] == "-t":
        seconds = float(rest[1])
        rest = rest[2:]
    device = Device(host, port)
    local, remote = device.open(b"shell:" + " ".join(rest).encode())
    if seconds is not None:
        timer = threading.Timer(seconds, device.close, args=(local, remote))
        timer.daemon = True
        timer.start()
    device.stream(local, remote, sys.stdout.buffer)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
