#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the argument count of the shared frontend exports in a product's
ArkTS declaration against the native binding.

Usage:
    python3 -B runtime/frontend/check-declarations.py NATIVE_FRONTEND_CPP INDEX_DTS...

NATIVE_FRONTEND_CPP  runtime/frontend/native_frontend.cpp, the single
                      implementation of the exports every product HAP carries
INDEX_DTS             a product's cpp/types/<library>/Index.d.ts; repeat for
                      each product

The native export table is the authority. A binding that forwards the call
info to a NativeFrontend member takes that member's argc; every other export
takes no arguments. A product that declares another count has a call refused
with EINVAL at run time, so nothing reaches the guest desktop.
"""
import argparse
from pathlib import Path
import re

EXPORT = re.compile(
    r'\{"(\w+)", nullptr, \[\]\(napi_env env, napi_callback_info info\) \{(.*?)\}, nullptr,',
    re.S)
FORWARDED = re.compile(r"\.(\w+)\(env, info\)")
# A member that reads arguments refuses a call of another count on this test.
MEMBER = re.compile(
    r"NativeFrontend::(\w+)\(napi_env env, napi_callback_info info\)\s*\{(.*?)\n\}",
    re.S)
MEMBER_ARGC = re.compile(r"\bargc != (\d+)")


def native_arities(source, path):
    members = {}
    for name, body in MEMBER.findall(source):
        counts = set(MEMBER_ARGC.findall(body))
        if len(counts) > 1:
            raise SystemExit(f"{path}: cannot tell how many arguments {name} takes")
        members[name] = int(counts.pop()) if counts else 0
    arities = {}
    for name, body in EXPORT.findall(source):
        forwarded = set(FORWARDED.findall(body))
        if not forwarded:
            arities[name] = 0
            continue
        if len(forwarded) != 1:
            raise SystemExit(f"{path}: export {name} forwards its call info to {sorted(forwarded)}")
        member = forwarded.pop()
        if member not in members:
            raise SystemExit(f"{path}: cannot tell how many arguments export {name} takes")
        arities[name] = members[member]
    if not arities:
        raise SystemExit(f"{path}: no export table found")
    return arities


def declared_arity(text, name):
    """Arguments of `export const name: (...) => ...`, or None when absent."""
    match = re.search(rf"export const {name}:\s*\(", text)
    if not match:
        return None
    depth = 0
    commas = 0
    argument = False
    for char in text[match.end() - 1:]:
        if char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
            if depth == 0:
                return commas + 1 if argument else 0
        elif depth == 1:
            if char == ",":
                commas += 1
            elif not char.isspace():
                argument = True
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("native_frontend", type=Path)
    parser.add_argument("declarations", nargs="+", type=Path, help="a product's Index.d.ts")
    args = parser.parse_args()
    arities = native_arities(args.native_frontend.read_text(), args.native_frontend)
    failures = []
    checked = 0
    for path in args.declarations:
        text = path.read_text()
        for name, expected in arities.items():
            found = declared_arity(text, name)
            if found is None:
                continue
            checked += 1
            if found != expected:
                failures.append(f"{path}: {name} takes {expected} arguments in "
                                f"{args.native_frontend.name}, declared with {found}")
    if failures:
        parser.exit(1, "\n".join(failures) + "\n")
    print(f"frontend declarations: {checked} shared exports agree with {args.native_frontend.name}")


if __name__ == "__main__":
    main()
