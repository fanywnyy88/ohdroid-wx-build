#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s LINUX_CHECKOUT KBUILD_OUTPUT\n' "$0" >&2
    exit 2
fi

linux_dir=$(cd -- "$1" && pwd -P)
output_dir=$(cd -- "$2" && pwd -P)
line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
test_dir="$output_dir/ohos-host-lifecycle-check"
mkdir -p -- "$test_dir"
host_source="$linux_dir/arch/um/os-OHOS"
cc_args=(
    -std=gnu11 -O2 -Wall -Wextra -Werror
    -D_GNU_SOURCE -D__UM_HOST__ -DUML_HOST_OHOS -DUML_HOST_EMBEDDED
    "-I$linux_dir/arch/um/include/shared"
    "-I$linux_dir/arch/um/include/shared/skas"
    "-I$linux_dir/arch/arm64/um/shared"
    "-I$output_dir/include"
    -include "$linux_dir/include/linux/kconfig.h"
    -include "$linux_dir/include/linux/kern_levels.h"
    -include user.h
)

"${HOSTCC:-cc}" "${cc_args[@]}" -Dmain=uml_test_entry -c "$host_source/main.c" -o "$test_dir/entry.o"
"${HOSTCC:-cc}" "${cc_args[@]}" "$line_dir/ohos-host-lifecycle-test.c" "$host_source/file.c" "$test_dir/entry.o" -Wl,--wrap=pread -o "$test_dir/check"
"$test_dir/check"

if [[ $(uname -m) == aarch64 ]]; then
    # The real UML context-switch assembly targets AArch64. Keep C code on
    # these stacks from using the host FP registers it does not save.
    "${HOSTCC:-cc}" -c "$linux_dir/arch/arm64/um/setjmp.S" -o "$test_dir/setjmp.o"
    "${HOSTCC:-cc}" "${cc_args[@]}" -mgeneral-regs-only -pthread \
        -Dsetjmp=kernel_setjmp -Dlongjmp=kernel_longjmp -Wl,-z,noexecstack \
        "$line_dir/ohos-carrier-test.c" "$test_dir/setjmp.o" \
        "$host_source/carrier.c" "$host_source/clock.c" "$host_source/fault_context.c" \
        "$host_source/file.c" "$host_source/irq.c" "$host_source/signal.c" "$host_source/time.c" \
        "$line_dir/../../runtime/session/carrier_signals.c" \
        -o "$test_dir/carrier"
    # Each UML image has one terminal carrier result. Load fresh state for each case.
    timeout 15s "$test_dir/carrier"
    timeout 15s "$test_dir/carrier" stop
else
    printf '%s\n' 'Carrier execution check requires an AArch64 host'
fi
