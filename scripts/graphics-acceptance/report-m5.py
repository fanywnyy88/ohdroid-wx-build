#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import bisect
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import re
import statistics


SCANOUT = re.compile(r'^(\d+\.\d+).* M5_SCANOUT (.*)')
KEY = re.compile(r'M5_KEY forward_us=(\d+)')
TRACE_TIME = re.compile(r'\s(\d+\.\d+): tracing_mark_write:')
FLUSH = re.compile(r'DoFlushBuffer name: \S+ queueId: (\d+) seq: (\d+)')
ACQUIRE = re.compile(r'AcquireBuffer success, .*? seq = (\d+)\. uniqueId = (\d+)')
SCENES = {
    'ulix': {'small', 'large', 'key'},
    'winetong': {'clear-vsync0', 'clear-vsync1', 'upload', 'compile-cold', 'compile-warm'},
}
VISIBLE = {'small', 'large', 'clear-vsync0', 'clear-vsync1', 'upload'}


def micros(text):
    seconds, fraction = text.split('.')
    return int(seconds) * 1000000 + int(fraction.ljust(6, '0')[:6])


def host_records(path):
    samples, keys, offsets = [], [], []
    with path.open(encoding='utf-8', errors='replace') as stream:
        for text in stream:
            match = SCANOUT.search(text)
            if match:
                fields = dict(re.findall(r'(\w+)=(\d+)\b', match[2]))
                row = {key: int(value) for key, value in fields.items()}
                samples.append(row)
                offsets.append(micros(match[1]) - row['posted_us'])
            elif match := KEY.search(text):
                keys.append(int(match[1]))
    if not samples:
        raise ValueError(f'no successful scanouts in {path}')
    return samples, keys, round(statistics.median(offsets))


def consumer_records(path, host):
    """Pair EGL submissions with RS acquisitions by buffer queue and sequence."""
    windows = sorted(host, key=lambda row: row['begin_us'])
    starts = [row['begin_us'] for row in windows]
    posted = {}
    consumed, scopes = [], Counter()
    with path.open(encoding='utf-8', errors='replace') as stream:
        for text in stream:
            flush, acquire = FLUSH.search(text), ACQUIRE.search(text)
            if not flush and not acquire:
                continue
            time = TRACE_TIME.search(text)
            if not time:
                continue
            stamp = micros(time[1])
            if flush:
                queue, sequence = flush.groups()
                index = bisect.bisect_right(starts, stamp) - 1
                if index < 0 or stamp > windows[index]['posted_us']:
                    posted.pop((queue, sequence), None)
                    continue
                posted[(queue, sequence)] = (windows[index]['posted_us'], stamp)
                scopes[queue] += 1
            else:
                sequence, queue = acquire.groups()
                record = posted.pop((queue, sequence), None)
                if record and stamp >= record[1]:
                    consumed.append((queue, *record, stamp))
    if not scopes:
        raise ValueError(f'no tracked app buffer queue in {path}')
    queue = scopes.most_common(1)[0][0]
    return sorted((post, flush, acquire) for scope, post, flush, acquire in consumed if scope == queue)


def quantiles(samples):
    ordered = sorted(samples)
    return [ordered[math.ceil(len(ordered) * p / 100) - 1] / 1000 for p in (50, 95)]


def emit(product, run, scene, metric, samples):
    if samples:
        print(product, run, scene, metric, len(samples), *(f'{q:.3f}' for q in quantiles(samples)), sep='\t')


def intervals(values):
    return [b - a for a, b in zip(values, values[1:])]


def report(root, product, guest_dir, trace):
    host, keys, offset = host_records(root / f'{product}-host.log')
    consumer = consumer_records(trace, host)
    paths = sorted(guest_dir.glob('run-*.jsonl'))
    if len(paths) != 3:
        raise ValueError(f'expected three {product} runs, found {len(paths)}')
    for run, path in enumerate(paths, 1):
        records = [json.loads(line) for line in path.read_text().splitlines()]
        if not any(row['event'] == 'done' and row.get('failures', 0) == 0 for row in records):
            raise ValueError(f'guest run did not complete: {path}')
        phases, stage_measurements = defaultdict(dict), defaultdict(list)
        for row in records:
            if row['event'] in ('begin', 'end'):
                phases[row.get('scene', row.get('name'))][row['event']] = row['wall_us'] - offset
            elif row['event'] == 'series':
                stage_measurements[(row['name'], row['metric'])] = row['samples_us']
            elif row['event'] == 'sample':
                stage_measurements[(row['scene'], 'server')].append(row['server_us'])
                stage_measurements[(row['scene'], 'sample_us')].append(row['wall_us'] - offset)
        if phases.keys() != SCENES[product]:
            raise ValueError(f'unexpected phases in {path}: {list(phases)}')
        for scene, bounds in phases.items():
            begin, end = bounds['begin'], bounds['end']
            if end <= begin:
                raise ValueError(f'invalid time window {path} {scene}')
            for (phase, metric), series in stage_measurements.items():
                if phase == scene and metric != 'sample_us':
                    emit(product, run, scene, 'guest_' + metric, series)
            if scene in ('small', 'large'):
                emit(product, run, scene, 'guest_frame', intervals(stage_measurements[(scene, 'sample_us')]))
            if scene.startswith('compile-'):
                if len(stage_measurements[(scene, 'compile')]) != 64:
                    raise ValueError(f'expected 64 shader samples in {path} {scene}')
                continue
            frames = [row for row in host if begin <= row['posted_us'] < end]
            acquired = [(post, flush, take) for post, flush, take in consumer if begin <= post < end]
            if scene in VISIBLE and (len(frames) < 2 or len(acquired) < 2):
                raise ValueError(f'no scanout cadence in {path} {scene}')
            for stage in ('finish', 'bind', 'store', 'fence', 'blit', 'swap', 'total'):
                emit(product, run, scene, 'host_' + stage, [row[stage] for row in frames])
            if scene != 'key':
                emit(product, run, scene, 'host_submit_interval', intervals([row['posted_us'] for row in frames]))
                emit(product, run, scene, 'rs_acquire_interval', intervals(sorted(take for _, _, take in acquired)))
            emit(product, run, scene, 'flush_to_rs_acquire', [take - flush for _, flush, take in acquired])
            if scene == 'key':
                presses = [stamp for stamp in keys if begin <= stamp < end]
                if len(presses) != 10:
                    raise ValueError(f'expected ten forwarded keys in {path}, saw {len(presses)}')
                submits, acquisitions = [], []
                for stamp in presses:
                    frame = next((row for row in host if row['begin_us'] >= stamp), None)
                    if frame and frame['posted_us'] - stamp < 150000:
                        submits.append(frame['posted_us'] - stamp)
                        take = next((take for post, _, take in consumer if post == frame['posted_us']), None)
                        if take is not None:
                            acquisitions.append(take - stamp)
                if len(submits) != len(presses) or len(acquisitions) != len(presses):
                    raise ValueError(f'unmatched forwarded key in {path}')
                emit(product, run, scene, 'key_to_submit', submits)
                emit(product, run, scene, 'key_to_rs_acquire', acquisitions)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Report M5 per-run guest, scanout and RenderService timing.')
    parser.add_argument('root', type=Path)
    parser.add_argument('product', choices=('ulix', 'winetong'))
    parser.add_argument('guest_dir', type=Path)
    parser.add_argument('trace', type=Path)
    args = parser.parse_args()
    print('product\trun\tscene\tmetric\tsamples\tp50_ms\tp95_ms')
    try:
        report(args.root, args.product, args.guest_dir, args.trace)
    except (ValueError, KeyError, OSError) as error:
        parser.exit(1, f'{error}\n')
