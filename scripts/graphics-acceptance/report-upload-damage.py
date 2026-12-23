#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
from collections import Counter, defaultdict
import csv
import json
import math
from pathlib import Path
import re


FLUSH = re.compile(r'M6_FLUSH id=(\d+) damage=([\d,]+) scanout=([\d,]+)')
BLIT = re.compile(r'M6_BLIT stage=(\w+) submit_us=\d+ src=(\d+x\d+) dst=(\d+x\d+) gpu_ns=(\d+)')
SYNC = re.compile(r'M6_SYNC stage=(\w+) extent=(\d+x\d+) elapsed_ns=(\d+)')


def percentiles(values, units, places=3):
    ordered = sorted(values)
    return tuple(f'{ordered[math.ceil(len(ordered) * p) - 1] / units:.{places}f}' for p in (0.50, 0.95))


def report_upload(path):
    rows = defaultdict(list)
    with path.open(newline='') as stream:
        for row in csv.DictReader(stream, delimiter='\t'):
            if row['run'] == 'done':
                break
            run, width, height = (int(row[name]) for name in ('run', 'width', 'height'))
            rows[(run, width, height, row['mode'], row['stage'])].append(
                (int(row['elapsed_us']), int(row['cpu_us'])))
        else:
            raise ValueError('upload fixture did not complete')
    sizes = {(run, width, height) for run, width, height, _, _ in rows}
    expected = {(run, *extent) for run in range(1, 4) for extent in ((256, 256), (960, 540), (1920, 1080))}
    if sizes != expected:
        raise ValueError(f'incomplete upload size matrix {sizes}')
    print('run\twidth\theight\tmode\tstage\tn\tp50_ms\tp95_ms\twall_sum_ms\tthread_cpu_sum_ms')
    for (run, width, height, mode, stage), samples in sorted(rows.items()):
        if len(samples) != (1 if mode == 'stream_drain' else 24):
            raise ValueError(f'incomplete samples {run} {width} {height} {mode} {stage}')
        elapsed, cpu = zip(*samples)
        print(run, width, height, mode, stage, len(samples), *percentiles(elapsed, 1000),
              f'{sum(elapsed) / 1000:.3f}', f'{sum(cpu) / 1000:.3f}', sep='\t')


def report_vulkan(path, paired=False, end_to_end=False):
    rounds = defaultdict(dict)
    metrics = ('ram', 'ram_cpu', 'mapped', 'mapped_cpu', 'submit', 'wait')
    lines = path.read_text().splitlines()
    methods = set()
    for line in lines:
        tag, *fields = line.split('\t')
        if tag != 'sample':
            continue
        method = fields.pop(0) if paired else ''
        methods.add(method)
        run, sample, *values = map(int, fields)
        group = rounds[method, run]
        if len(values) != len(metrics) or sample in group:
            raise ValueError(f'invalid Vulkan sample {method}/{run}/{sample}')
        group[sample] = values
    expected_rounds = {(method, run) for method in methods for run in (1, 2, 3)}
    if not rounds or set(rounds) != expected_rounds or any(set(rows) != set(range(1, 25)) for rows in rounds.values()):
        raise ValueError('incomplete Vulkan sample matrix')
    if lines[-1] != f'pass\tverified={81 * len(methods)}':
        raise ValueError('Vulkan fixture did not verify all readbacks')
    print(('method\t' if paired else '') + 'run\tmetric\tn\tp50_ms\tp95_ms')
    for (method, run), rows in sorted(rounds.items()):
        label = (method,) if paired else ()
        for metric, values in zip(metrics, zip(*rows.values())):
            print(*label, run, metric, len(values), *percentiles(values, 1000000), sep='\t')
        if end_to_end:
            mapped_to_fence = [row[2] + row[4] + row[5] for row in rows.values()]
            print(*label, run, 'mapped_to_fence', len(rows), *percentiles(mapped_to_fence, 1000000), sep='\t')


def wall_us(stamp):
    seconds, fraction = stamp.split('.')
    return int(seconds) * 1000000 + int(fraction.ljust(6, '0')[:6])


def report_scanout(host, guest):
    # GPU results are read on later frames. Exclude phase transitions and the
    # initial window paint from the Hilog wall-clock windows.
    flushes, blits = [], []
    for line in host.read_text(encoding='utf-8', errors='replace').splitlines():
        if match := FLUSH.search(line):
            _, damage, scanout = match.groups()
            flushes.append((wall_us(line.split()[0]), damage, scanout))
        elif match := BLIT.search(line):
            stage, source, destination, gpu_ns = match.groups()
            blits.append((wall_us(line.split()[0]), stage + '_gpu', f'{source}/{destination}', int(gpu_ns)))
        elif match := SYNC.search(line):
            stage, extent, elapsed_ns = match.groups()
            blits.append((wall_us(line.split()[0]), stage + '_completion', extent, int(elapsed_ns)))
    print('run\tscene\tmetric\tdetail\tn\tp50_ms\tp95_ms')
    for run in range(1, 4):
        path = guest / f'run-{run}.jsonl'
        records = [json.loads(line) for line in path.read_text().splitlines()]
        if not any(row['event'] == 'done' for row in records):
            raise ValueError(f'incomplete scene run {run}')
        for scene in ('small', 'large'):
            times = {row['event']: row['wall_us'] for row in records
                     if row['scene'] == scene and row['event'] in ('begin', 'end')}
            start, end = times['begin'] + 500000, times['end'] - 500000
            rectangles = Counter((damage, scanout) for stamp, damage, scanout in flushes if start <= stamp < end)
            if not rectangles:
                raise ValueError(f'no flush rectangles in run {run} {scene}')
            for (damage, scanout), count in sorted(rectangles.items()):
                print(run, scene, 'flush', f'{damage}/{scanout}', count, '-', '-', sep='\t')
            gpu = defaultdict(list)
            for stamp, stage, extent, duration in blits:
                if start <= stamp < end:
                    gpu[(stage, extent)].append(duration)
            if not {'store_gpu', 'window_gpu'}.issubset(stage for stage, _ in gpu):
                raise ValueError(f'no usable GPU timer samples in run {run} {scene}')
            for (stage, extent), values in sorted(gpu.items()):
                print(run, scene, stage, extent, len(values), *percentiles(values, 1000000, 6), sep='\t')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Summarize the M6 upload and scanout measurements.')
    group = parser.add_subparsers(dest='mode', required=True)
    upload = group.add_parser('upload')
    upload.add_argument('samples', type=Path)
    vulkan = group.add_parser('vulkan')
    vulkan.add_argument('samples', type=Path)
    vulkan.add_argument('--paired', action='store_true')
    vulkan.add_argument('--end-to-end', action='store_true')
    scanout = group.add_parser('scanout')
    scanout.add_argument('host', type=Path)
    scanout.add_argument('guest', type=Path)
    args = parser.parse_args()
    try:
        if args.mode == 'upload':
            report_upload(args.samples)
        elif args.mode == 'vulkan':
            report_vulkan(args.samples, args.paired, args.end_to_end)
        else:
            report_scanout(args.host, args.guest)
    except (KeyError, ValueError, OSError) as error:
        parser.exit(1, f'{error}\n')
