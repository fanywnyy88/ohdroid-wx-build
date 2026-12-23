#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the shared UML launch contract marker in ELF files or HAP members."""
import argparse
from pathlib import Path
import re
import sys
import zipfile

MARKER = re.compile(rb"UML_LAUNCH_SHA256=([0-9a-f]{64})\x00")


def read_elf(paths):
    return [(path, Path(path).read_bytes()) for path in paths]


def read_zip(path, members):
    try:
        with zipfile.ZipFile(path) as archive:
            return [(member, archive.read(member)) for member in members]
    except KeyError as error:
        raise SystemExit(f"{path}: {error.args[0]}") from None
    except zipfile.BadZipFile as error:
        raise SystemExit(f"{path}: not a ZIP archive ({error})") from None


def check(blobs, expected):
    digests = []
    for name, data in blobs:
        found = MARKER.findall(data)
        if len(found) != 1:
            raise SystemExit(
                f"{name}: expected one UML_LAUNCH_SHA256 marker, found {len(found)}")
        digests.append((name, found[0].decode()))
    if expected is not None:
        for name, digest in digests:
            if digest != expected:
                raise SystemExit(f"{name}: launch contract {digest} != expected {expected}")
    values = {digest for _, digest in digests}
    if len(values) != 1:
        detail = ", ".join(f"{name}={digest}" for name, digest in digests)
        raise SystemExit(f"launch contract mismatch: {detail}")
    print(f"launch-contract={digests[0][1]}")
    print("launch-pair=match")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zip", help="HAP or ZIP containing the two libraries")
    parser.add_argument("--member", action="append", default=[],
                        help="member path inside --zip; repeat for each library")
    parser.add_argument("--expected", help="digest every input must carry")
    parser.add_argument("elf", nargs="*", help="ELF files to check")
    args = parser.parse_args()
    if args.zip:
        if args.elf:
            parser.error("ELF paths and --zip are mutually exclusive")
        if not args.member:
            parser.error("--zip requires at least one --member")
        blobs = read_zip(args.zip, args.member)
    else:
        if args.member:
            parser.error("--member requires --zip")
        if not args.elf:
            parser.error("at least one ELF file or --zip is required")
        blobs = read_elf(args.elf)
    check(blobs, args.expected)


if __name__ == "__main__":
    main()
