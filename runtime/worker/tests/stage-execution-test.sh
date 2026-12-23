#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Exercise the shared stage-execution helper with synthetic workers.
#
#   bash runtime/worker/tests/stage-execution-test.sh
#
# The helper only needs the engine marker and a manifest; the synthetic files
# keep this test independent of an OHOS toolchain and of built workers.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
helper="$here/stage-execution.sh"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT

printf 'plain gadget worker\n' > "$tmp/worker-gadget.so"
printf 'UML_A64_ENGINE=jit\n' > "$tmp/worker-jit.so"
printf 'UML_X86_ENGINE=fex\n' > "$tmp/worker-fex.so"
printf 'UML_A64_ENGINE=jit\nUML_X86_ENGINE=fex\n' > "$tmp/worker-both.so"

permission=$(python3 -B "$here/add-jit-permission.py" --print)
if [[ $permission != 'ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY' ]]; then
    printf 'FAIL permission authority prints %s\n' "$permission" >&2
    exit 1
fi

permission_count()
{
    python3 -B - "$1" <<'PY'
import json
import sys

manifest = json.load(open(sys.argv[1], encoding="utf-8"))
name = "ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY"
print(sum(1 for entry in manifest["module"].get("requestPermissions", [])
          if entry.get("name") == name))
PY
}

failures=0
run()
{
    local name=$1 worker=$2 execution=$3 expect_status=$4 expect_record=$5 expect_permission=$6
    local dir="$tmp/$name"
    mkdir -- "$dir"
    printf '{"module": {}}\n' > "$dir/module.json5"
    local status=0
    bash "$helper" --worker="$worker" --execution="$execution" \
        --manifest="$dir/module.json5" --record="$dir/record.txt" \
        >"$dir/log" 2>&1 || status=$?
    local actual_permission
    actual_permission=$(permission_count "$dir/module.json5")
    if [[ $status -ne $expect_status ]]; then
        printf 'FAIL %s: exit %s, expected %s\n' "$name" "$status" "$expect_status"
        sed -n '1,5p' "$dir/log" >&2
        failures=$((failures + 1))
        return
    fi
    if [[ -n $expect_record && $(cat "$dir/record.txt" 2>/dev/null) != "$expect_record" ]]; then
        printf 'FAIL %s: record %s, expected %s\n' "$name" \
            "$(cat "$dir/record.txt" 2>/dev/null || echo missing)" "$expect_record"
        failures=$((failures + 1))
        return
    fi
    if (( actual_permission != expect_permission )); then
        printf 'FAIL %s: %s permission entries, expected %s\n' \
            "$name" "$actual_permission" "$expect_permission"
        failures=$((failures + 1))
        return
    fi
    printf 'PASS %s\n' "$name"
}

run gadget-auto "$tmp/worker-gadget.so" auto 0 gadget 0
run gadget-requested "$tmp/worker-gadget.so" gadget 0 gadget 0
run jit-auto "$tmp/worker-jit.so" auto 0 jit 1
run jit-requested "$tmp/worker-jit.so" jit 0 jit 1
repeat_status=0
bash "$helper" --worker="$tmp/worker-jit.so" --execution=jit \
    --manifest="$tmp/jit-requested/module.json5" --record="$tmp/jit-requested/record.txt" \
    >"$tmp/jit-requested/repeat.log" 2>&1 || repeat_status=$?
repeat_count=$(permission_count "$tmp/jit-requested/module.json5")
if (( repeat_status != 0 || repeat_count != 1 )); then
    printf 'FAIL jit-repeat: exit %s, %s permission entries\n' "$repeat_status" "$repeat_count"
    failures=$((failures + 1))
else
    printf 'PASS jit-repeat\n'
fi
run fex-auto "$tmp/worker-fex.so" auto 0 fex 1
run mismatch-jit "$tmp/worker-jit.so" gadget 1 '' 0
run mismatch-gadget "$tmp/worker-gadget.so" jit 1 '' 0
run both-markers "$tmp/worker-both.so" auto 1 '' 0
run missing-worker "$tmp/worker-missing.so" auto 1 '' 0

if (( failures != 0 )); then
    printf '%s stage-execution cases failed\n' "$failures" >&2
    exit 1
fi
printf 'all stage-execution cases passed\n'
