#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Pack a sparse raw disk as a gzip-compressed Android sparse image."""

import argparse
import errno
import gzip
import os
from pathlib import Path
import shutil
import struct


BLOCK = 4096
HEADER = struct.Struct("<I4H4I")
CHUNK = struct.Struct("<HHII")
MAGIC = 0xED26FF3A
RAW = 0xCAC1
HOLE = 0xCAC3
RAW_LIMIT = 64 * 1024 * 1024


def data_extents(file, size):
    offset = 0
    while offset < size:
        try:
            start = os.lseek(file.fileno(), offset, os.SEEK_DATA)
        except OSError as error:
            if error.errno == errno.ENXIO:
                break
            raise
        end = os.lseek(file.fileno(), start, os.SEEK_HOLE)
        yield start // BLOCK * BLOCK, min(size, (end + BLOCK - 1) // BLOCK * BLOCK)
        offset = end


def disk_chunks(file, size):
    end = 0
    for start, stop in data_extents(file, size):
        if start > end:
            yield HOLE, end, start - end
        for offset in range(max(start, end), stop, RAW_LIMIT):
            yield RAW, offset, min(RAW_LIMIT, stop - offset)
        end = stop
    if end < size:
        yield HOLE, end, size - end


def pack(image, output):
    size = image.stat().st_size
    if not size or size % BLOCK or size // BLOCK > 0xFFFFFFFF:
        raise ValueError("invalid raw disk size")
    with image.open("rb") as source, output.open("xb") as archive:
        chunks = list(disk_chunks(source, size))
        with gzip.GzipFile(filename="", fileobj=archive, mode="wb", compresslevel=3, mtime=0) as packed:
            packed.write(HEADER.pack(MAGIC, 1, 0, HEADER.size, CHUNK.size,
                                     BLOCK, size // BLOCK, len(chunks), 0))
            for kind, offset, length in chunks:
                packed.write(CHUNK.pack(kind, 0, length // BLOCK,
                                        CHUNK.size + (length if kind == RAW else 0)))
                if kind == RAW:
                    source.seek(offset)
                    while length:
                        data = source.read(min(length, shutil.COPY_BUFSIZE))
                        if not data:
                            raise OSError("unexpected end of raw disk")
                        packed.write(data)
                        length -= len(data)


def check(archive, expected_size):
    with gzip.open(archive, "rb") as packed:
        magic, major, minor, header, chunk, block, blocks, count, checksum = HEADER.unpack(
            packed.read(HEADER.size))
    if (magic, major, minor, header, chunk, block, checksum) != (
            MAGIC, 1, 0, HEADER.size, CHUNK.size, BLOCK, 0):
        raise ValueError("unsupported sparse disk header")
    if blocks * block != expected_size or not 0 < count <= blocks:
        raise ValueError(f"seed disk has {blocks * block} bytes, expected {expected_size}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    writer = commands.add_parser("pack")
    writer.add_argument("image", type=Path)
    writer.add_argument("archive", type=Path)
    checker = commands.add_parser("check")
    checker.add_argument("archive", type=Path)
    checker.add_argument("size", type=int)
    args = parser.parse_args()
    try:
        if args.command == "pack":
            pack(args.image, args.archive)
        else:
            check(args.archive, args.size)
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
