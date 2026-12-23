#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
from collections import defaultdict
from pathlib import Path
import re

from console_records import console_records


RESPONSE = re.compile(r'UML_GPU_RESOURCE_RESPONSE seq=(\d+) command=0x([0-9a-f]+) resource=(\d+) response=0x([0-9a-f]+)')
RUN = re.compile(r'UML_PRIME_READERS_RUN=(\d+)')
PASS = re.compile(r'UML_PRIME_READERS=pass readers=2 frames=64 resource=(\d+) targets=(\d+),(\d+)')
DRAINED = re.compile(r'UML_PRIME_READERS_DRAINED=(\d+)')
CREATE_BLOB = 0x10C
CREATE_3D = 0x204
UNREF = 0x102
OK_NODATA = 0x1100


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify(log):
    rows = []
    run = 0
    resources = None
    drained = False
    done = False
    responses = defaultdict(list)

    def finish():
        require(resources is not None and drained, f'incomplete PRIME run {run}')
        expected_create = dict(zip(resources, (CREATE_BLOB, CREATE_3D, CREATE_3D)))
        require(len(expected_create) == 3, f'non-distinct probe resources in run {run}')
        created = {resource for resource, events in responses.items()
                   if any(command != UNREF for _, command, _ in events)}
        require(expected_create.keys() <= created, f'missing create response in run {run}')
        for resource in sorted(created):
            events = responses[resource]
            seq = [entry[0] for entry in events]
            commands = [entry[1] for entry in events]
            results = [entry[2] for entry in events]
            kind = expected_create.get(resource, commands[0])
            require(commands == [kind, UNREF] and kind != UNREF and seq[0] < seq[1]
                    and results == [OK_NODATA, OK_NODATA],
                    f'run {run} resource {resource} has incomplete or failed responses {events}')
            rows.append((run, resource, 'probe' if resource in expected_create else 'auxiliary',
                         f'0x{kind:x}', *seq, f'0x{results[0]:x}', f'0x{results[1]:x}'))

    with log.open('rb') as stream:
        for line in console_records(stream):
            if match := RUN.search(line):
                if run:
                    finish()
                require(int(match[1]) == run + 1, 'unexpected PRIME run order')
                run += 1
                resources = None
                drained = False
                responses.clear()
            elif 'UML_PRIME_READERS_CHECK_DONE' in line:
                require(run == 3, f'expected 3 PRIME runs, saw {run}')
                finish()
                done = True
                break
            elif run and (match := PASS.search(line)):
                require(resources is None, f'duplicate pass marker in run {run}')
                resources = tuple(map(int, match.groups()))
            elif run and (match := DRAINED.search(line)):
                require(resources is not None and int(match[1]) == run and not drained,
                        f'unexpected drain marker in run {run}')
                drained = True
            elif run and (match := RESPONSE.search(line)):
                seq, command, resource, result = match.groups()
                responses[int(resource)].append((int(seq), int(command, 16), int(result, 16)))
    require(done, 'missing end of PRIME run')
    return rows


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Check successful Virtio GPU create and unref responses for PRIME runs.')
    parser.add_argument('log', type=Path)
    args = parser.parse_args()
    try:
        rows = verify(args.log)
    except (ValueError, OSError) as error:
        parser.exit(1, f'{error}\n')
    print('run\tresource\trole\tcommand\tcreate_seq\tunref_seq\tcreate_response\tunref_response')
    for row in rows:
        print(*row, sep='\t')
