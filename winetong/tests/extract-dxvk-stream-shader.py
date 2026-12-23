#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
import argparse
import base64
import hashlib
import re
import subprocess
from pathlib import Path


def extract(log, bits, driver):
    selection = f"bits={bits} driver={driver}"
    header = re.compile(
        rf"\bWINETONG_DXVK_GS_DUMP {selection} shader=(GS_[0-9a-fA-F]{{40}}\.spv) "
        r"size=([0-9]+) sha256=([0-9a-f]{64})\s*$"
    )
    frame = re.compile(rf"\bWINETONG_DXVK_GS_DUMP_CHUNK {selection} index=([0-9]+) data=([A-Za-z0-9+/=]+)\s*$")
    metadata = []
    chunks = {}
    with log.open(encoding="utf-8", errors="replace") as stream:
        for line in stream:
            if match := header.search(line):
                metadata.append(match.groups())
            if match := frame.search(line):
                index, payload = match.groups()
                index = int(index)
                if index in chunks:
                    raise ValueError(f"duplicate shader chunk {index}")
                chunks[index] = payload

    if len(metadata) != 1 or not chunks or sorted(chunks) != list(range(len(chunks))):
        raise ValueError(f"expected one complete shader dump for {selection}")
    name, size, digest = metadata[0]
    module = base64.b64decode("".join(chunks[index] for index in range(len(chunks))), validate=True)
    if len(module) != int(size) or hashlib.sha256(module).hexdigest() != digest:
        raise ValueError("shader size or SHA256 mismatch")
    subprocess.run(["spirv-val", "--target-env", "vulkan1.3", "-"], input=module, check=True)
    assembly = subprocess.run(["spirv-dis", "-"], input=module, check=True, stdout=subprocess.PIPE).stdout
    if (not re.search(rb"OpEntryPoint Geometry %\S+ \"main\"", assembly)
            or not re.search(rb"OpExecutionMode %\S+ Xfb\b", assembly)
            or not re.search(rb"OpExecutionMode %\S+ OutputTriangleStrip\b", assembly)
            or not all(tag in assembly for tag in (b'"xfb0"', b'"xfb1"'))):
        raise ValueError("shader is not the triangle stream-output geometry module")
    return name, digest, module


def main():
    parser = argparse.ArgumentParser(description="Recover a stock DXVK stream-output GS from a WineTong guest log")
    parser.add_argument("log", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--bits", choices=("32", "64"), default="64")
    parser.add_argument("--driver", choices=("venus", "lavapipe"), default="venus")
    args = parser.parse_args()
    try:
        name, digest, module = extract(args.log, args.bits, args.driver)
        args.output.write_bytes(module)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")
    print(f"{name} {digest} {args.output}")


if __name__ == "__main__":
    main()
