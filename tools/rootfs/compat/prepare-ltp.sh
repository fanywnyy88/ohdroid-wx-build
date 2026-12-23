#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
if (( $# != 3 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT ULIX_KERNEL_CONFIG NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi
dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
revision=$(cat "$dir/../../../kernel/mainline-6.18/kernarium.rev")
test_config=$(realpath -- "$2")
mkdir -- "$3"
out=$(realpath -- "$3")
git -C "$1" show "$revision:tests/integration/ltp/verified-tests.tsv" > "$out/upstream.tsv"
python3 - "$dir/ltp.tsv" "$out/upstream.tsv" "$test_config" > "$out/cases.tsv" <<'PY'
import sys
from pathlib import Path

cases, upstream, config = (Path(name).read_text().splitlines() for name in sys.argv[1:])
options = set(config)
index = {}
for line in upstream:
    if line and not line.startswith("#"):
        fields = line.split("\t")
        index[tuple(fields[:2])] = fields
for row in cases:
    if not row or row.startswith("#"):
        continue
    scenario, test, required = row.split()
    actual = index[(scenario, test)]
    if actual[2] != test or actual[3] != "pass":
        sys.exit(f"{test} is not a plain upstream passing case")
    if required != "-" and f"CONFIG_{required}=y" not in options:
        sys.exit(f"{test} requires CONFIG_{required}=y")
    print(test, actual[4], sep="\t")
PY
install -m 755 "$dir/run-ltp" "$out/run-ltp"
install -m 644 "$test_config" "$out/kernel.config"
printf 'LTP_COMPAT_SET=%s\n' "$(wc -l < "$out/cases.tsv")"
