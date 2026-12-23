#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 5 )); then
    printf 'usage: %s KERNARIUM_CHECKOUT FEX_CHECKOUT LLVM_19_1_7_SOURCE OHOS_NDK NEW_OUTPUT_DIR\n' "$0" >&2
    exit 2
fi

port=$(cd -- "$(dirname -- "$0")" && pwd -P)
kernarium=$(realpath -- "$1")
fex=$(realpath -- "$2")
llvm=$(realpath -- "$3")
ndk=$(realpath -- "$4")
output=$(realpath -m -- "$5")
jobs=${UML_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
host_clang=$(command -v clang)
host_clangxx=$(command -v clang++)
ndk_bin="$ndk/llvm/bin"
ndk_lib="$ndk/llvm/lib/aarch64-linux-ohos"
resource_dir=$("$ndk_bin/clang" -print-resource-dir)
revision=$(<"$port/../../kernel/mainline-6.18/kernarium.rev")
read -r fex_version fex_rev < <(
    git -C "$kernarium" show "$revision:dependencies/manifest.tsv" |
        awk -F '\t' '$1=="fex"{print $2, $5}'
)

llvm_version="$llvm/cmake/Modules/LLVMVersion.cmake"
llvm_revision=cd708029e0b2869e80abe31ddb175f7c35361f90
if [[ -e "$llvm/.git" ]]; then
    test "$(git -C "$llvm" rev-parse HEAD)" = "$llvm_revision"
    test -z "$(git -C "$llvm" status --porcelain)"
fi
grep -q 'set(LLVM_VERSION_MAJOR 19)' "$llvm_version"
grep -q 'set(LLVM_VERSION_MINOR 1)' "$llvm_version"
grep -q 'set(LLVM_VERSION_PATCH 7)' "$llvm_version"
mkdir -- "$output"

# Use the OHOS C ABI and startup objects with a compiler and C++ runtime
# that support FEXCore's atomic_ref and polymorphic allocators.
toolchain="$output/ohos-aarch64.cmake"
cat > "$toolchain" <<CMAKE
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER "$host_clang")
set(CMAKE_CXX_COMPILER "$host_clangxx")
set(CMAKE_ASM_COMPILER "$host_clang")
set(CMAKE_C_COMPILER_TARGET aarch64-linux-ohos)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-ohos)
set(CMAKE_ASM_COMPILER_TARGET aarch64-linux-ohos)
set(CMAKE_SYSROOT "$ndk/sysroot")
set(CMAKE_C_FLAGS_INIT "-resource-dir $resource_dir -B$ndk_bin -B$ndk_lib -D__MUSL__")
set(CMAKE_CXX_FLAGS_INIT "-resource-dir $resource_dir -B$ndk_bin -B$ndk_lib -D__MUSL__")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld -L$ndk_lib")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld -L$ndk_lib")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
CMAKE

source_dir="$output/source"
"$port/prepare-x86-fex.sh" "$kernarium" "$fex" "$source_dir"
git -C "$source_dir" apply "$port/x86-fex-ohos-build.patch" "$port/x86-fex-ohos-memory.patch"

cxx_prefix="$output/libcxx"
cxx_namespace=$(<"$port/fex-libcxx-namespace.txt")
cmake -S "$llvm/runtimes" -B "$output/llvm-build" \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$cxx_prefix" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    '-DLLVM_ENABLE_RUNTIMES=libcxx;libcxxabi;libunwind' -DLLVM_INCLUDE_TESTS=OFF \
    -DLIBCXX_INCLUDE_TESTS=OFF -DLIBCXXABI_INCLUDE_TESTS=OFF -DLIBUNWIND_INCLUDE_TESTS=OFF \
    -DLIBCXX_INCLUDE_BENCHMARKS=OFF -DLIBCXX_ENABLE_SHARED=OFF -DLIBCXXABI_ENABLE_SHARED=OFF \
    -DLIBUNWIND_ENABLE_SHARED=OFF -DLIBCXX_HAS_MUSL_LIBC=ON \
    "-DLIBCXX_ABI_NAMESPACE=$cxx_namespace" -DLIBCXXABI_USE_LLVM_UNWINDER=ON \
    -DLIBCXXABI_HAS_CXA_THREAD_ATEXIT_IMPL=OFF \
    -DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=ON -DLIBCXX_STATICALLY_LINK_ABI_IN_STATIC_LIBRARY=ON
cmake --build "$output/llvm-build" --parallel "$jobs"
cmake --install "$output/llvm-build"

build="$output/fex-build"
cmake -S "$source_dir" -B "$build" -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=Release \
    "-DCMAKE_CXX_FLAGS=-nostdinc++ -isystem $cxx_prefix/include/c++/v1" \
    -DFEXCORE_EMBEDDED=ON "-DOVERRIDE_VERSION=$fex_version" "-DOVERRIDE_HASH=$fex_rev" \
    -DTUNE_CPU=none -DTUNE_ARCH=generic -DHAS_CLANG_PRESERVE_ALL=OFF -DENABLE_LTO=OFF \
    -DENABLE_CCACHE=OFF -DENABLE_FEX_ALLOCATOR=OFF -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF \
    -DENABLE_OFFLINE_TELEMETRY=OFF -DENABLE_GDB_SYMBOLS=OFF -DBUILD_TESTING=OFF \
    -DBUILD_FEXCONFIG=OFF -DBUILD_THUNKS=OFF -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON \
    -DCMAKE_DISABLE_FIND_PACKAGE_xxhash=ON -DCMAKE_DISABLE_FIND_PACKAGE_unordered_dense=ON
cmake --build "$build" --parallel "$jobs" --target FEXCore JemallocDummy fmt xxhash
printf '%s\n' "$revision" > "$output/kernarium.rev"
