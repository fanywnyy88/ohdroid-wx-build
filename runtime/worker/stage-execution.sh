#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Verify a worker's execution backend, apply the writable-code permission and
# record the backend for a product stage.
#
# Usage:
#   bash runtime/worker/stage-execution.sh --worker=WORKER_SO \
#       --execution=auto|gadget|jit|fex --manifest=MODULE_JSON5 \
#       [--record=FILE]
#
# WORKER_SO       Built uml_shell_worker.so
# MODULE_JSON5    Staged entry module.json5; receives
#                 ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY when the
#                 worker carries a writable-code engine
# --execution     auto accepts the worker marker; gadget, jit or fex require it
# --record        Optional file; receives one line with the detected backend
#
# The engine marker is the only stage-time evidence that survives strip:
# UML_A64_ENGINE=jit for the AArch64 JIT and UML_X86_ENGINE=fex for FEXCore.
# A worker without either marker is a gadget worker. The permission is added
# through add-jit-permission.py, so repeated stages do not duplicate it.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd -P)

usage()
{
    printf 'usage: %s --worker=WORKER_SO --execution=auto|gadget|jit|fex --manifest=MODULE_JSON5 [--record=FILE]\n' "$0" >&2
}

fail()
{
    printf '[stage-execution] %s\n' "$*" >&2
    exit 1
}

worker=
requested=
manifest=
record=
while (( $# > 0 )); do
    case $1 in
        --worker=*) worker=${1#*=}; shift ;;
        --execution=*) requested=${1#*=}; shift ;;
        --manifest=*) manifest=${1#*=}; shift ;;
        --record=*) record=${1#*=}; shift ;;
        *) usage; exit 2 ;;
    esac
done

[[ -n $worker && -n $requested && -n $manifest ]] || { usage; exit 2; }
case $requested in
    auto|gadget|jit|fex) ;;
    *) fail "unknown execution: $requested" ;;
esac
[[ -f $worker ]] || fail "worker not found: $worker"
[[ -f $manifest ]] || fail "manifest not found: $manifest"

detected=gadget
if grep -aq 'UML_A64_ENGINE=jit' "$worker"; then
    detected=jit
fi
if grep -aq 'UML_X86_ENGINE=fex' "$worker"; then
    [[ $detected == gadget ]] || fail "worker carries both A64 JIT and FEX markers: $worker"
    detected=fex
fi
if [[ $requested != auto && $requested != "$detected" ]]; then
    fail "staging requests $requested but the worker carries $detected: $worker"
fi

permission=none
if [[ $detected == jit || $detected == fex ]]; then
    python3 -B "$here/add-jit-permission.py" "$manifest"
    permission=writable-code
fi
if [[ -n $record ]]; then
    printf '%s\n' "$detected" > "$record"
fi

printf '[stage-execution] requested=%s detected=%s permission=%s\n' \
    "$requested" "$detected" "$permission"
