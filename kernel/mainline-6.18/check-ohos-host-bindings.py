#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Find OHOS host calls that link to a same-named definition in vmlinux."""

import argparse
import os
from pathlib import Path
import subprocess


# These calls intentionally use UML's process bridges, kernel formatting or
# ordinary C string functions with the same contract in the kernel.
INTENTIONAL = {
    "arch/um/drivers/cow_user.o": {"strcat", "strcpy"},
    "arch/um/drivers/fd.o": {"sprintf"},
    "arch/um/kernel/config.o": {"exit", "printf"},
    "arch/um/os-OHOS/umid.o": {"snprintf"},
    "arch/um/os-OHOS/util.o": {"snprintf"},
    "fs/hostfs/hostfs_user.o": {"strcpy", "strcspn"},
}

KERNEL_STACK_SYMBOLS = {"__stack_chk_fail", "__stack_chk_guard"}


def symbols(path, *options):
    output = subprocess.check_output([os.getenv("NM", "nm"), *options, str(path)], text=True)
    return {words[-1].split("@")[0] for line in output.splitlines() if len(words := line.split()) >= 2}


def check_image_end(vmlinux):
    # The embedded kernel rounds _end to a 16 KiB native page before mapping RAM.
    # Check all PT_LOAD ranges, including segments left behind by llvm-objcopy.
    # _end may be associated with .modinfo in the linker's symbol table.
    table = vmlinux.with_name("System.map").read_text()
    end, = (int(fields[0], 16) for line in table.splitlines()
            if len(fields := line.split()) == 3 and fields[2] == "_end")
    headers = subprocess.check_output([os.getenv("READELF", "readelf"), "-Wl", str(vmlinux)], text=True)
    load_end = max(int(fields[2], 16) + int(fields[5], 16) for line in headers.splitlines()
                   if (fields := line.split()) and fields[0] == "LOAD")
    native_page = 16 * 1024
    first_ram = (end + native_page - 1) & -native_page
    if load_end > first_ram:
        raise SystemExit(f"ELF load range ends at {load_end:#x} past first RAM alias {first_ram:#x}")
    print(f"Verified ELF load end {load_end:#x} before first RAM alias {first_ram:#x}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kbuild_output", type=Path)
    parser.add_argument("ohos_libc", type=Path)
    args = parser.parse_args()
    root = args.kbuild_output
    config = set((root / ".config").read_text().splitlines())
    required = set()
    stack_protected = "CONFIG_STACKPROTECTOR_STRONG=y" in config
    if stack_protected:
        required.update(KERNEL_STACK_SYMBOLS)
    if "CONFIG_HARDENED_USERCOPY=y" in config:
        required.add("__check_object_size")
    if required:
        missing = required - symbols(root / "vmlinux.unstripped", "--defined-only")
        if missing:
            parser.exit(1, "Missing kernel hardening definitions: " + ", ".join(sorted(missing)) + "\n")
        print("Verified kernel hardening definitions: " + ", ".join(sorted(required)))
    overlapping = symbols(args.ohos_libc, "-D", "--defined-only") & symbols(root / "vmlinux", "--defined-only")
    checked = 0
    unexpected = []
    commands = list((root / "arch/um").rglob(".*.o.cmd"))
    commands.extend((root / "fs/hostfs").glob(".*.o.cmd"))
    for command in sorted(commands):
        if "--target=aarch64-linux-ohos" not in command.read_text().split("\n", 1)[0]:
            continue
        obj = command.with_name(command.name[1:-4])
        if not obj.is_file():
            continue
        checked += 1
        relative = obj.relative_to(root).as_posix()
        undefined = symbols(obj, "--undefined-only")
        collisions = undefined & overlapping
        if stack_protected:
            collisions.update(undefined & KERNEL_STACK_SYMBOLS)
        for name in sorted(collisions):
            if name not in INTENTIONAL.get(relative, ()):
                unexpected.append(f"{relative}: {name}")
    if not checked:
        parser.exit(1, "No OHOS host objects were found\n")
    if unexpected:
        parser.exit(1, "Unexpected internal bindings of OHOS host calls\n" + "\n".join(unexpected) + "\n")
    check_image_end(root / "vmlinux")
    print(f"Verified libc symbol bindings for {checked} OHOS host objects")


if __name__ == "__main__":
    main()
