#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Add the writable-code permission to a staged module.json5."""

import json
import sys
from pathlib import Path

PERMISSION = "ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY"


def main() -> int:
    if len(sys.argv) == 2 and sys.argv[1] == "--print":
        print(PERMISSION)
        return 0
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} MODULE_JSON5 | --print", file=sys.stderr)
        return 2
    path = Path(sys.argv[1])
    manifest = json.loads(path.read_text())
    module = manifest["module"]
    permissions = module.setdefault("requestPermissions", [])
    if not any(entry.get("name") == PERMISSION for entry in permissions):
        permissions.append({"name": PERMISSION})
    path.write_text(json.dumps(manifest, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
