#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 3 ]]; then
    printf 'usage: %s LINUX_CHECKOUT OHOS_NDK BUILD_DIR\n' "$0" >&2
    exit 2
fi

linux_dir=$(cd -- "$1" && pwd -P)
ndk_dir=$(cd -- "$2" && pwd -P)
mkdir -p -- "$3"
build_dir=$(cd -- "$3" && pwd -P)
case "$build_dir/" in
    "$linux_dir/"*) printf 'Select an output directory outside %s\n' "$linux_dir" >&2; exit 2 ;;
esac

llvm_bin="$ndk_dir/llvm/bin"
line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
kbuild=(
    make -C "$linux_dir" "O=$build_dir"
    ARCH=um SUBARCH=arm64 UML_HOST_OS=OHOS
    "UML_OHOS_SYSROOT=$ndk_dir/sysroot"
    "LLVM=$llvm_bin/" "HOSTCC=${HOSTCC:-cc}"
)
"${kbuild[@]}" "KCONFIG_ALLCONFIG=$line_dir/ohos-shell.config" allnoconfig
objects=(
    arch/um/os-OHOS/carrier.o
    arch/um/os-OHOS/clock.o
    arch/um/os-OHOS/file.o
    arch/um/os-OHOS/irq.o
    arch/um/os-OHOS/main.o
    arch/um/os-OHOS/memory.o
    arch/um/os-OHOS/fault_context.o
    arch/um/os-OHOS/signal.o
    arch/um/os-OHOS/skas_mem.o
    arch/um/os-OHOS/start_up.o
    arch/um/os-OHOS/time.o
    arch/um/os-OHOS/umid.o
    arch/um/os-OHOS/util.o
    arch/um/drivers/fd.o
    arch/um/kernel/config.o
    arch/um/kernel/physmem.o
    arch/um/kernel/skas/mmu_darwin.o
    arch/um/kernel/skas/embedded_guest.o
    arch/um/kernel/stacktrace.o
    arch/arm64/um/registers.o
)
"${kbuild[@]}" "${objects[@]}"

constants="$build_dir/include/generated/user_constants.h"
awk '
    $1 == "#define" { value[$2] = $3 }
    END {
        if (value["HOST_X0"] != "0" || value["HOST_X8"] != "8" ||
            value["HOST_FP"] != "29" || value["HOST_LR"] != "30" ||
            value["HOST_SP"] != "31" || value["HOST_IP"] != "32" ||
            value["HOST_PSTATE"] != "33" || value["UM_FRAME_SIZE"] != "272") {
            print "Unexpected guest register offsets or frame size" > "/dev/stderr"
            exit 1
        }
    }
' "$constants"

printf '%s\n' 'Verified guest register offsets and 272-byte frame'
"$llvm_bin/llvm-readelf" -h "${objects[@]/#/$build_dir/}"
"$llvm_bin/llvm-nm" "$build_dir/arch/um/os-OHOS/clock.o" "$build_dir/arch/um/os-OHOS/memory.o"
