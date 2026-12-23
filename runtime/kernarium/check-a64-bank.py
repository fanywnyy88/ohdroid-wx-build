#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the linked OHOS A64 gadget region, helper veneers and RELRO tables."""

import argparse
import json
from pathlib import Path
import struct
import subprocess
import sys


# The order, alignment and phase from Kernarium's engine.S and gadget_region.order.
PARTS = (
    ("bank", "bank", 16384, 48),
    ("forward", "forward_section", 64, 16),
    ("vector_forward", "vector_forward_section", 64, 48),
    ("cold", "cold_section", 64, 4),
    ("afp", "afp_section", 64, 0),
    ("veneer", "veneer_section", 16, 0),
    ("runs", "runs_section", 64, 0),
)
A32_PARTS = (
    ("a32_bank", "a32_bank_section", 64, 0),
    ("a32_cold", "a32_cold_section", 64, 0),
    ("a32_veneer", "a32_veneer_section", 16, 0),
)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def fields(metadata, table, field):
    return [row[field] for row in metadata[table]]


def contains(segment, address, size):
    start = segment["VirtualAddress"]
    return start <= address and address + size <= start + segment["MemSize"]


def section_data(image, section):
    start = section["Offset"]
    return image[start:start + section["Size"]]


def check(path, readobj, target, network_worker, aarch32, gpu_worker):
    metadata = subprocess.check_output([
        str(readobj), "--elf-output-style=JSON", "--file-headers",
        "--program-headers", "--sections", "--symbols", str(path),
    ])
    metadata = next(iter(json.loads(metadata)[0].values()))
    require(metadata["FileSummary"]["Format"] == "elf64-littleaarch64" and
            metadata["ElfHeader"]["Type"] == "SharedObject (0x3)", "expected AArch64 DSO")
    image = path.read_bytes()
    sections = {row["Name"]["Value"]: row for row in fields(metadata, "Sections", "Section")}
    symbols = {row["Name"]["Value"]: row["Value"] for row in fields(metadata, "Symbols", "Symbol")}
    segments = fields(metadata, "ProgramHeaders", "ProgramHeader")
    loads = [row for row in segments if row["Type"]["Value"] == "PT_LOAD"]
    executable = [row for row in loads if row["Flags"]["RawFlags"] & 1]
    relro, = [row for row in segments if row["Type"]["Value"] == "PT_GNU_RELRO"]
    stack, = [row for row in segments if row["Type"]["Value"] == "PT_GNU_STACK"]
    require(all(row["Flags"]["RawFlags"] == 5 for row in executable), "writable executable load")
    require(not stack["Flags"]["RawFlags"] & 1, "executable stack")

    text = sections[".text.uml_arm64_gadgets"]
    base, size = text["Address"], text["Size"]
    end = base + size
    require(text["Flags"]["RawFlags"] == 6 and text["AddressAlignment"] >= 16384 and base % 16384 == 0,
            "gadget region is not aligned RX")
    require(any(contains(row, base, size) and
                text["Offset"] == row["Offset"] + base - row["VirtualAddress"] and
                text["Offset"] + size <= row["Offset"] + row["FileSize"] for row in executable),
            "gadget region is not backed by an RX file range")
    code = section_data(image, text)
    previous_end = base
    parts = PARTS[:-1] + A32_PARTS + PARTS[-1:] if aarch32 else PARTS
    for name, label, alignment, phase in parts:
        start = symbols[f"uml_arm64_gadget_region_{name}"]
        begin = symbols[f"uml_arm64_gadget_{label}_begin"]
        stop = symbols[f"uml_arm64_gadget_{label}_end"]
        require(start == ((previous_end + alignment - 1) & -alignment) and
                begin == start + phase and begin < stop <= end, f"invalid {name} layout")
        for index, (word,) in enumerate(struct.iter_unpack("<I", code[begin - base:stop - base])):
            pc = begin + 4 * index
            destination = target(word, pc)
            if name.endswith("veneer"):
                if (word & 0xFC000000 != 0x14000000 or base <= destination < end or
                        not any(contains(row, destination, 4) for row in executable)):
                    raise ValueError(f"invalid helper veneer at {pc:#x}")
            elif (not word or word & 0x1E000000 == 0x04000000 or
                  word & 0x9E000000 == 0x80000000 or
                  (destination is not None and not base <= destination < end)):
                raise ValueError(f"invalid {name} instruction {word:#010x} at {pc:#x}")
        previous_end = stop
    require(previous_end == end, "extra bytes after the region")

    table = sections[".data.rel.ro"]
    table_start = table["Address"]
    table_end = table_start + table["Size"]
    require(contains(relro, table_start, table["Size"]), "pointer tables are outside RELRO")
    pointers = 0
    for name, section in sections.items():
        kind = section["Type"]["Value"]
        if not section["Flags"]["RawFlags"] & 2 or kind not in ("SHT_REL", "SHT_RELA", "SHT_RELR"):
            continue
        require(kind == "SHT_RELA", f"unhandled relocation section {name}")
        for offset, info, addend in struct.iter_unpack("<QQq", section_data(image, section)):
            if any(contains(row, offset, 1) for row in executable):
                raise ValueError(f"runtime relocation writes RX at {offset:#x}")
            if info == 1027 and base <= addend < end:  # R_AARCH64_RELATIVE, symbol index zero
                require(contains(relro, offset, 8), f"gadget pointer at {offset:#x} is outside RELRO")
                if table_start <= offset <= table_end - 8:
                    pointers += 1
    require(pointers > 0, "gadget pointer relocations missing")

    dynstr = section_data(image, sections[".dynstr"])
    needed = set()
    for tag, value in struct.iter_unpack("<qQ", section_data(image, sections[".dynamic"])):
        require(tag != 22 and not (tag == 30 and value & 4), "DT_TEXTREL or DF_TEXTREL")
        if tag == 1:
            needed.add(dynstr[value:dynstr.index(b"\0", value)].decode("ascii"))
    required = {"libc.so", "libc++_shared.so", "libhilog_ndk.z.so"}
    if network_worker or gpu_worker:
        require("UmlShellWorkerMain" in symbols, "expected a shell worker")
    if network_worker:
        required.add("libnet_connection.so")
    if gpu_worker:
        required.update({"libEGL.so", "libGLESv3.so", "libnative_window.so"})
    if gpu_worker == "venus":
        required.update({"libnative_buffer.so", "libvulkan.so"})
    allowed = required | ({"libz.so"} if "UmlShellWorkerMain" in symbols else set())
    require(required <= needed <= allowed,
            f"unexpected worker dependencies {sorted(needed)}")
    profile = "A64/A32" if aarch32 else "A64"
    print(f"{size} bytes of {profile} gadgets, {pointers} RELRO pointers, dependencies {', '.join(sorted(needed))}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    parser.add_argument("readobj", type=Path)
    parser.add_argument("image", type=Path)
    parser.add_argument("--network-worker", action="store_true", help="require the OHOS network dependency")
    parser.add_argument("--gpu-worker", choices=("virgl", "venus"), help="require the selected OHOS GPU dependencies")
    parser.add_argument("--aarch32", action="store_true", help="check the ARM/Thumb gadget sections as well")
    args = parser.parse_args()
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(args.snapshot / "tests/tooling/support"))
    from a64_pc_relative import target

    try:
        check(args.image, args.readobj, target, args.network_worker, args.aarch32, args.gpu_worker)
    except (ValueError, KeyError, struct.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{args.image}: {error}\n")


if __name__ == "__main__":
    main()
