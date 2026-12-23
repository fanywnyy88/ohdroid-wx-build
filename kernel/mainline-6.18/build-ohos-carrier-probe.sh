#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if (( $# != 4 )); then
    printf 'usage: %s LINUX_CHECKOUT KBUILD_OUTPUT OHOS_NDK OUTPUT_SO\n' "$0" >&2
    exit 2
fi

linux_dir=$(cd -- "$1" && pwd -P)
output_dir=$(cd -- "$2" && pwd -P)
ndk_dir=$(cd -- "$3" && pwd -P)
line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)

"$ndk_dir/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$ndk_dir/sysroot" \
    -D_GNU_SOURCE -D__UM_HOST__ -DUML_HOST_OHOS -DUML_HOST_EMBEDDED \
    -DUML_OHOS_DEVICE_FIXTURE -Dsetjmp=kernel_setjmp -Dlongjmp=kernel_longjmp \
    -I"$linux_dir/arch/um/include/shared" -I"$linux_dir/arch/um/include/shared/skas" \
    -I"$linux_dir/arch/arm64/um/shared" -I"$output_dir/include" \
    -include "$linux_dir/include/linux/kconfig.h" -include "$linux_dir/include/linux/kern_levels.h" \
    -include user.h -std=gnu11 -O2 -mgeneral-regs-only -ffixed-x18 -fPIC -pthread \
    -shared -Wl,-Bsymbolic,-z,noexecstack,-z,text,--no-undefined \
    "$line_dir/ohos-carrier-test.c" "$output_dir/arch/arm64/um/setjmp.o" \
    "$line_dir/../../runtime/session/carrier_signals.c" \
    "$output_dir"/arch/um/os-OHOS/{carrier,clock,fault_context,file,irq,signal,time}.o \
    -l:libhilog_ndk.z.so -o "$4"
"$ndk_dir/llvm/bin/llvm-readelf" --file-header --dynamic "$4"
