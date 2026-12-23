#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later

set -euo pipefail
export LC_ALL=C

if (( $# < 1 || $# > 3 )); then
    printf '%s\n' "usage: $0 VMLINUX [OHOS_LIBC [MMU_ARCHIVE]]" >&2
    exit 2
fi

line_dir=$(cd -- "$(dirname -- "$0")" && pwd -P)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
inventories=("$line_dir/ohos-shell-imports.tsv")
if [[ ${UML_OHOS_DISK_KERNEL:-0} == 1 || ${UML_OHOS_SYSTEM_KERNEL:-0} == 1 || ${UML_OHOS_NETWORK_KERNEL:-0} == 1 ]]; then
    inventories+=("$line_dir/ohos-disk-imports.tsv")
fi
if [[ ${UML_OHOS_SYSTEM_KERNEL:-0} == 1 || ${UML_OHOS_NETWORK_KERNEL:-0} == 1 ]]; then
    inventories+=("$line_dir/ohos-system-imports.tsv")
fi
if [[ ${UML_OHOS_NETWORK_KERNEL:-0} == 1 ]]; then
    inventories+=("$line_dir/ohos-network-imports.tsv")
fi
if [[ ${UML_OHOS_SMP_KERNEL:-0} == 1 ]]; then
    inventories+=("$line_dir/ohos-smp-imports.tsv")
fi
remove="$work/no-exclusions"
: > "$remove"
if [[ ${UML_OHOS_X86_GUEST:-0} == 1 ]]; then
    inventories+=("$line_dir/x86_64/imports.tsv")
    remove="$line_dir/x86_64/imports-arm64-only.txt"
fi
# Dedicated name for the HostFS import-list check; the probe marker variable
# is no longer read here.
if [[ ${UML_OHOS_HOSTFS_IMPORTS:-0} == 1 ]]; then
    inventories+=("$line_dir/ohos-hostfs-imports.tsv")
fi
readelf_bin=${READELF:-readelf}
symbols=$("$readelf_bin" --wide --dyn-syms "$1")
relocations=$("$readelf_bin" --wide --relocs "$1")

observed=$(
    printf '%s\n' "$symbols" "$relocations" |
        awk '
            $7 == "UND" && $8 != "" { imports[$8] = $5 }
            $3 ~ /^R_AARCH64_(ABS64|GLOB_DAT|JUMP_SLOT)$/ { used[$5] = 1 }
            END {
                for (symbol in imports)
                    printf "%s\t%s\t%s\n", symbol, imports[symbol], used[symbol] ? "yes" : "no"
            }
        ' | sort
)
inventory=$(awk -F '\t' 'BEGIN { OFS = FS } FILENAME == ARGV[1] { excluded[$1] = 1; next }
    !/^#/ && NF && !($1 in excluded) { print $1, $2, $3, $4 }' "$remove" "${inventories[@]}" | sort)
expected=$(cut -f1-3 <<<"$inventory")
printf '%s\n' "$expected" > "$work/expected"
printf '%s\n' "$observed" > "$work/observed"
diff -u "$work/expected" "$work/observed"

if [[ ${UML_OHOS_PRINT_IMPORT_CONTRACT:-0} == 1 ]]; then
    if [[ ${UML_OHOS_HOSTFS_IMPORTS:-0} == 1 ]]; then
        strings -a "$1" > "$work/kernel-strings"
        if ! grep -Fxq 'UML_HOSTFS_SLOT_ABI=2' "$work/kernel-strings"; then
            printf 'The selected UML kernel lacks the numbered HostFS slot ABI: %s\n' "$1" >&2
            exit 1
        fi
        inventory+=$'\nUML_HOSTFS_SLOT_ABI=2'
    fi
    digest=$(sha256sum <<<"$inventory")
    printf 'UML_KERNEL_IMPORTS_SHA256=%s\n' "${digest%% *}"
fi

if (( $# >= 2 )); then
    libc_symbols=$("$readelf_bin" --wide --dyn-syms "$2")
    exports=$(awk '$7 != "UND" && $8 != "" { sub(/@.*/, "", $8); print $8 }' <<< "$libc_symbols" | sort -u)
    printf '%s\n' "$exports" > "$work/libc-exports"
    missing=$(awk -F '\t' '$4 == "ohos-libc" { print $1 }' "${inventories[@]}" |
        sort -u |
        comm -23 - "$work/libc-exports")
    if [[ -n $missing ]]; then
        printf '%s\n' "$missing" | sed 's/^/OHOS libc is missing /' >&2
        exit 1
    fi
fi

if (( $# == 3 )); then
    mmu_symbols=$("${NM:-nm}" --defined-only "$3")
    exports=$(awk 'NF == 3 { print $3 }' <<< "$mmu_symbols" | sort -u)
    printf '%s\n' "$exports" > "$work/mmu-exports"
    missing=$(awk -F '\t' '$4 == "runtime-memory" || $4 == "runtime-mmu" { print $1 }' "${inventories[@]}" |
        sort -u |
        comm -23 - "$work/mmu-exports")
    if [[ -n $missing ]]; then
        printf '%s\n' "$missing" | sed 's/^/OHOS MMU archive is missing /' >&2
        exit 1
    fi
fi

awk -F '\t' '$3 == "yes" { used++ } NF { total++ }
    END { printf "Verified %d undefined symbols (%d used by relocations)\n", total, used }' <<< "$expected"
