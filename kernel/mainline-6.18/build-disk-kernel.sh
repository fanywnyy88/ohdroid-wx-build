#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

if (( $# != 3 && $# != 4 )); then
    printf 'usage: %s LINUX_CHECKOUT OHOS_NDK BUILD_DIR [SHARED_PROFILE | PRODUCT_PROFILE.tsv]\n' "$0" >&2
    exit 2
fi

line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
linux_dir=$(realpath -- "$1")
ndk=$(realpath -- "$2")
mkdir -p -- "$3"
build=$(realpath -- "$3")
profile=${4:-disk}
series="$line_dir/ohos-patches/series.tsv"
x86_kernel=0
fragments=("$line_dir/ohos-shell.config" "$line_dir/ohos-disk.config")
linux_hardening=0
system_kernel=0
network_kernel=0
smp_kernel=0
hostfs_imports=0
virtual_terminal=0
product_tree=
case "$profile" in
    disk) ;;
    ubuntu-system)
        fragments+=("$line_dir/ohos-ubuntu-system.config")
        system_kernel=1
        ;;
    ubuntu-network|ubuntu-network-smp|ubuntu-network-smp-io|ubuntu-network-smp-reclaim|ubuntu-linux-parity)
        fragments+=("$line_dir/ohos-ubuntu-system.config" "$line_dir/ohos-ubuntu-network.config")
        if [[ $profile != ubuntu-network ]]; then
            fragments+=("$line_dir/ohos-smp.config")
            smp_kernel=1
        fi
        case "$profile" in
            ubuntu-network-smp-io|ubuntu-network-smp-reclaim|ubuntu-linux-parity)
                fragments+=("$line_dir/ohos-virtio-poc.config" "$line_dir/ohos-linux-io.config"
                    "$line_dir/ohos-smp-io.config" "$line_dir/ohos-virtio-vsock.config"
                    "$line_dir/ohos-sock-loopback.config") ;;
        esac
        case "$profile" in
            ubuntu-network-smp-reclaim|ubuntu-linux-parity)
                fragments+=("$line_dir/ohos-smp-reclaim.config") ;;
        esac
        if [[ $profile == ubuntu-linux-parity ]]; then
            fragments+=("$line_dir/ohos-linux-parity.config")
        fi
        system_kernel=1
        network_kernel=1
        ;;
    ubuntu-linux-hardening)
        fragments+=("$line_dir/ohos-ubuntu-system.config" "$line_dir/ohos-ubuntu-network.config"
            "$line_dir/ohos-smp.config" "$line_dir/ohos-virtio-poc.config" "$line_dir/ohos-linux-io.config"
            "$line_dir/ohos-smp-reclaim.config" "$line_dir/ohos-linux-parity.config"
            "$line_dir/ohos-linux-hardening.config" "$line_dir/ohos-smp-io.config"
            "$line_dir/ohos-virtio-vsock.config" "$line_dir/ohos-sock-loopback.config")
        linux_hardening=1
        system_kernel=1
        network_kernel=1
        smp_kernel=1
        ;;
    virtio-poc)
        fragments+=("$line_dir/ohos-ubuntu-system.config" "$line_dir/ohos-virtio-poc.config")
        system_kernel=1
        ;;
    gpu-2d)
        fragments+=("$line_dir/ohos-ubuntu-system.config" "$line_dir/ohos-virtio-poc.config"
            "$line_dir/ohos-gpu-2d.config")
        system_kernel=1
        ;;
    *.tsv)
        manifest=$(realpath -- "$profile")
        manifest_dir=$(dirname -- "$manifest")
        slice=
        while IFS=$'\t' read -r key value extra; do
            case "$key" in ''|\#*) continue ;; esac
            if [[ -z $value || -n $extra ]]; then
                printf 'Invalid entry in %s: %s %s\n' "$manifest" "$key" "$value" >&2
                exit 2
            fi
            case "$key:$value" in
                slice:arm64|slice:x86_64)
                    [[ -z $slice ]] || { printf 'Duplicate kernel slice in %s\n' "$manifest" >&2; exit 2; }
                    slice=$value
                    ;;
                source-tree:*)
                    if [[ -n $product_tree || ! $value =~ ^[0-9a-f]{40}$ ]]; then
                        printf 'Invalid product source tree in %s\n' "$manifest" >&2
                        exit 2
                    fi
                    product_tree=$value
                    ;;
                feature:system) system_kernel=1 ;;
                feature:network) network_kernel=1 ;;
                feature:smp) smp_kernel=1 ;;
                feature:hostfs) hostfs_imports=1 ;;
                feature:hardening) linux_hardening=1 ;;
                feature:vt) virtual_terminal=1 ;;
                fragment:@kernel/*)
                    fragments+=("$line_dir/${value#@kernel/}")
                    ;;
                fragment:*)
                    fragments+=("$manifest_dir/$value")
                    ;;
                *)
                    printf 'Unsupported entry in %s: %s %s\n' "$manifest" "$key" "$value" >&2
                    exit 2
                    ;;
            esac
        done < "$manifest"
        case "$slice" in
            arm64) ;;
            x86_64)
                x86_kernel=1
                series="$line_dir/x86_64/series.tsv"
                ;;
            *) printf 'Missing kernel slice in %s\n' "$manifest" >&2; exit 2 ;;
        esac
        if (( (network_kernel || hostfs_imports) && !system_kernel )); then
            printf 'Invalid capability combination in %s\n' "$manifest" >&2
            exit 2
        fi
        ;;
    *) printf 'unknown disk kernel profile: %s\n' "$profile" >&2; exit 2 ;;
esac

expected=${product_tree:-$(awk '$1 == "tree" { print $2 }' "$series")}
test "$(git -C "$linux_dir" rev-parse 'HEAD^{tree}')" = "$expected"
test -z "$(git -C "$linux_dir" status --porcelain)"
if (( system_kernel && !x86_kernel )); then
    fragments+=("$line_dir/ohos-aarch32.config")
fi
if (( hostfs_imports )); then
    fragments+=("$line_dir/ohos-hostfs.config")
fi
cat "${fragments[@]}" > "$build/disk.config"
# The OHOS UML link model adds its own --target=aarch64-unknown-linux-gnu to
# CFLAGS_vmlinux; a --target given earlier is overridden by that one, so the
# linker looks in a sysroot directory without the historical libutil/librt/
# libpthread archives. Append the NDK target and sysroot after all arguments.
uml_cc="$build/uml-ohos-cc.sh"
cat > "$uml_cc" <<EOF
#!/bin/sh
exec "$ndk/llvm/bin/clang" "\$@" --target=aarch64-linux-ohos --sysroot="$ndk/sysroot"
EOF
chmod +x "$uml_cc"
kbuild=(make -C "$linux_dir" "O=$build" ARCH=um SUBARCH=arm64 UML_HOST_OS=OHOS
    "UML_OHOS_SYSROOT=$ndk/sysroot" "LLVM=$ndk/llvm/bin/" "HOSTCC=${HOSTCC:-cc}"
    "CC=$uml_cc")
"${kbuild[@]}" "KCONFIG_ALLCONFIG=$build/disk.config" allnoconfig
if (( virtual_terminal )); then
    # VT is visible only under EXPERT. Enable it after resolving the normal
    # profile so the resulting config retains its syscall and filesystem defaults.
    "$linux_dir/scripts/config" --file "$build/.config" --enable EXPERT --enable VT --disable VT_CONSOLE
    "${kbuild[@]}" olddefconfig
fi
if grep -Fxq 'CONFIG_CFG80211=y' "$build/.config"; then
    # cfg80211's regulatory-database signature check defaults on and needs
    # OpenSSL for Kbuild's certs/extract-cert, which this product does not
    # ship. Both that check and CRDA are visible only under EXPERT; enable
    # the prompts after the profile resolves, turn the two off, and let
    # olddefconfig settle the rest on their defaults. The freshly visible
    # trusted-keyring default would still build extract-cert for its own
    # certificates, and the product loads none, so it stays off too.
    "$linux_dir/scripts/config" --file "$build/.config" --enable EXPERT \
        --enable CFG80211_CERTIFICATION_ONUS \
        --disable CFG80211_REQUIRE_SIGNED_REGDB --disable CFG80211_CRDA_SUPPORT \
        --disable SYSTEM_TRUSTED_KEYRING --disable SYSTEM_REVOCATION_LIST
    "${kbuild[@]}" olddefconfig
fi
if ! grep -Fxq 'CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE=y' "$build/.config"; then
    printf 'kernel config did not select performance optimization\n' >&2
    exit 1
fi
while IFS= read -r option; do
    if ! grep -Fqx "$option" "$build/.config"; then
        printf 'kernel config did not select %s\n' "$option" >&2
        exit 1
    fi
done < <(sed -n '/^CONFIG_.*=y$/p' "${fragments[@]:1}")
if (( linux_hardening )) && ! grep -Fxq 'CONFIG_KERNEL_STACK_ORDER=4' "$build/.config"; then
    printf 'kernel config did not select a 64 KiB UML kernel stack\n' >&2
    exit 1
fi
if ! "${kbuild[@]}" -j"${UML_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}" vmlinux; then
    printf 'kernel link failed; showing the failing command\n' >&2
    "${kbuild[@]}" V=1 -j1 vmlinux || true
    exit 1
fi

libc="$ndk/sysroot/usr/lib/aarch64-linux-ohos/libc.so"
export READELF="$ndk/llvm/bin/llvm-readelf" NM="$ndk/llvm/bin/llvm-nm"
python3 -B "$line_dir/check-ohos-host-bindings.py" "$build" "$libc"
if ! checks=$(UML_OHOS_DISK_KERNEL=1 UML_OHOS_SYSTEM_KERNEL=$system_kernel UML_OHOS_NETWORK_KERNEL=$network_kernel \
    UML_OHOS_X86_GUEST=$x86_kernel UML_OHOS_SMP_KERNEL=$smp_kernel UML_OHOS_HOSTFS_IMPORTS=$hostfs_imports \
    UML_OHOS_PRINT_IMPORT_CONTRACT=1 bash "$line_dir/check-shell-imports.sh" "$build/vmlinux" "$libc"); then
    printf '%s\n' "$checks" >&2
    exit 1
fi
printf '%s\n' "$checks"
"$READELF" -Whld "$build/vmlinux" > "$build/vmlinux.elf.txt"
if grep -E '\(TEXTREL\)|^[[:space:]]+LOAD.*RWE' "$build/vmlinux.elf.txt"; then
    exit 1
fi
sha256sum "$build/.config" "$build/vmlinux" > "$build/inputs.sha256"

kernel_hash=$(sha256sum -- "$build/vmlinux")
config_hash=$(sha256sum -- "$build/.config")
series_hash=$(sha256sum -- "$series")
imports_hash=$(sed -n 's/^UML_KERNEL_IMPORTS_SHA256=//p' <<<"$checks")
abi_header="$linux_dir/arch/um/os-Darwin/uml_darwin_abi_identity.h"
abi_version=$(sed -nE 's/^#define DARWIN_UML_ABI_VERSION ([0-9]+)U$/\1/p' "$abi_header")
abi_fingerprint=$(sed -nE 's/^#define DARWIN_UML_ABI_FINGERPRINT (0x[0-9a-f]+)ULL$/\1/p' "$abi_header")
if [[ ! $abi_version =~ ^[0-9]+$ || ! $abi_fingerprint =~ ^0x[0-9a-f]{16}$ ]]; then
    printf 'Invalid UML bridge identity in %s\n' "$abi_header" >&2
    exit 1
fi
guest_slice=arm64
if (( x86_kernel )); then
    guest_slice=x86_64
fi
cat > "$build/vmlinux.contract.new" <<EOF
format=2
host_machine=AArch64
guest_slice=$guest_slice
bridge_abi_version=$abi_version
bridge_abi_fingerprint=$abi_fingerprint
source_tree=$expected
series_sha256=${series_hash%% *}
kernel_sha256=${kernel_hash%% *}
config_sha256=${config_hash%% *}
imports_sha256=$imports_hash
disk=1
system=$system_kernel
network=$network_kernel
smp=$smp_kernel
hostfs=$hostfs_imports
EOF
mv -- "$build/vmlinux.contract.new" "$build/vmlinux.contract"
