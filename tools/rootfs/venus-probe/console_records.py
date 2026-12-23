# SPDX-License-Identifier: GPL-2.0-or-later


def console_records(stream):
    """Read guest records from a raw capture or a PID-filtered Ulix Hilog capture."""
    prefix = b'/UMLConsole: '
    pending = bytearray()
    hilog = False
    for line in stream:
        line = line.rstrip(b'\n')
        if prefix in line:
            hilog = True
            chunk = line.split(prefix, 1)[1]
            pending.extend(chunk)
            # A Hilog entry can end in the middle of a guest console line.
            # The guest line's CR survives Hilog's own LF separator.
            while b'\r' in pending:
                end = pending.index(b'\r')
                yield pending[:end].decode('utf-8', errors='replace')
                del pending[:end + 1]
        elif not hilog:
            yield line.decode('utf-8', errors='replace')
