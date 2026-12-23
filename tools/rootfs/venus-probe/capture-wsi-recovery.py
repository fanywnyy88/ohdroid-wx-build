#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import os
from pathlib import Path
import re
import subprocess
import time

from console_records import console_records


def capture(device, path):
    remote = f'/data/local/tmp/ulix-wsi-recovery-{os.getpid()}-{path.name}'
    time.sleep(0.22)
    try:
        subprocess.run([*device, 'shell', 'snapshot_display', '-f', remote],
                       check=True, timeout=8, stdout=subprocess.DEVNULL)
        subprocess.run([*device, 'file', 'recv', remote, str(path)],
                       check=True, timeout=8, stdout=subprocess.DEVNULL)
    finally:
        subprocess.run([*device, 'shell', 'rm', remote], timeout=4, stdout=subprocess.DEVNULL)
    payload = path.read_bytes()
    if not payload.startswith(b'\xff\xd8\xff') or not payload.endswith(b'\xff\xd9'):
        raise ValueError(f'invalid screenshot {path}')


def collect(args):
    device = [args.hdc, '-t', args.target]
    device_type = subprocess.check_output([*device, 'shell', 'param', 'get', 'const.product.devicetype'],
                                          text=True, timeout=5).strip()
    if device_type != 'tablet':
        raise ValueError(f'expected tablet, got {device_type!r}')
    args.images.mkdir()
    frame = re.compile(r'UML_WSI_LIFECYCLE_(FIRST|FRAME|OLD) wsi=' + args.wsi +
                       r' round=(\d+) phase=(\d+) (?:extent=\d+x\d+|accepted=(\d+)) rgb=([0-9a-f]{6})')
    required = {('frame', str(r), str(p)) for r in (1, 2) for p in (1, 2, 3)}
    required |= {('first', str(r), str(p)) for r in (1, 2) for p in (2, 3)}
    captured = set()
    deadline = time.monotonic() + args.timeout
    while time.monotonic() < deadline:
        try:
            with args.log.open('rb') as stream:
                lines = list(console_records(stream))
        except FileNotFoundError:
            lines = []
        for line in lines:
            if 'UML_WSI_LIFECYCLE_ERROR' in line or 'UML_WAYLAND_ERROR' in line:
                raise ValueError(line)
            if not (event := frame.search(line)) or event[4] == '0':
                continue
            stage, round_id, phase = event[1].lower(), event[2], event[3]
            key = stage, round_id, phase
            if key not in captured:
                path = args.images / f'{args.wsi}-{round_id}-{phase}-{stage}.jpeg'
                capture(device, path)
                captured.add(key)
                print(f'{event[0]} {path.name}', flush=True)
        if any(f'UML_WSI_LIFECYCLE_DONE wsi={args.wsi} rounds=2' in line for line in lines):
            if required - captured:
                raise ValueError(f'missing required samples {sorted(required - captured)}')
            print(f'{args.wsi} {len(captured)} phase samples')
            return
        time.sleep(0.12)
    raise ValueError('timeout waiting for WSI recovery result')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Capture Ulix WSI recovery screenshots on the Pad.')
    parser.add_argument('wsi', choices=('wayland', 'xcb'))
    parser.add_argument('log', type=Path, help='live guest or PID-filtered Hilog capture')
    parser.add_argument('images', type=Path, help='new screenshot directory')
    parser.add_argument('--target', required=True, help='explicit hdc Pad target')
    parser.add_argument('--hdc', default='hdc', help='hdc executable')
    parser.add_argument('--timeout', type=int, default=120, help='collection deadline in seconds')
    try:
        collect(parser.parse_args())
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        parser.exit(1, f'{error}\n')
