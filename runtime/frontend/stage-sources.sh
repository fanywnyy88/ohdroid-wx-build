#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Stage the common frontend sources and one or more product directories into
# an existing HAP stage directory.
#
# Usage:
#   bash runtime/frontend/stage-sources.sh --source=head|tree --stage=DIR \
#       PRODUCT_DIR...
#
# --source=head  Archive the current Git HEAD (the default product build).
# --source=tree  Archive tracked and untracked working-tree files.
# --stage=DIR    Existing directory; the product stage script creates it.
# PRODUCT_DIR    Product source directory relative to the repository root.
#
# The common source list is the single authority for the frontend, session
# headers, display headers, memory backing and input protocol that every
# product HAP carries. Product-specific files (disk seeds, resources, signing
# inputs and release form) stay in each product stage script. The shared
# frontend exports are declared again in each product's Index.d.ts;
# check-declarations.py refuses a declaration that leaves the binding.
set -euo pipefail

usage()
{
    printf 'usage: %s --source=head|tree --stage=DIR PRODUCT_DIR...\n' "$0" >&2
}

fail()
{
    printf '[stage-sources] %s\n' "$*" >&2
    exit 1
}

if (( $# < 3 )); then
    usage
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/../.." && pwd -P)
source_mode=
stage=
products=()
while (( $# > 0 )); do
    case $1 in
        --source=*) source_mode=${1#*=}; shift ;;
        --stage=*) stage=${1#*=}; shift ;;
        --) shift; products+=("$@"); break ;;
        -*) fail "unknown option: $1" ;;
        *) products+=("$1"); shift ;;
    esac
done

case ${source_mode:-} in
    head|tree) ;;
    *) fail "--source must be head or tree" ;;
esac
[[ -n $stage ]] || fail "--stage is required"
[[ ${#products[@]} -gt 0 ]] || fail "at least one product directory is required"
stage=$(realpath -m -- "$stage")
[[ -d $stage ]] || fail "stage directory does not exist: $stage"
for product in "${products[@]}"; do
    [[ $product != /* && $product != *..* ]] || fail "invalid product directory: $product"
    [[ -d $root/$product ]] || fail "product directory not found: $product"
done

common=(
    runtime/frontend
    runtime/session/worker_report.hpp
    runtime/session/worker_launch.hpp
    runtime/session/worker_camera.h
    runtime/session/worker_gnss.h
    runtime/session/uml_shell.h
    runtime/session/launch_contract.cmake
    runtime/session/launch_headers.txt
    runtime/display/frame_channel.hpp
    runtime/display/frame_receiver.hpp
    runtime/display/native_window.cpp
    runtime/display/native_window.hpp
    runtime/ohos-native-optimization.cmake
    runtime/memory/ram_backing.c
    runtime/memory/ram_backing.h
    runtime/virtio/input_channel.hpp
    runtime/gamepad/agp1.cpp
    runtime/gamepad/agp1.hpp
)
for product in "${products[@]}"; do
    if [[ $product == ulix ]]; then
        common+=(runtime/worker/disk_image.cpp runtime/worker/disk_image.hpp)
        break
    fi
done
paths=("${common[@]}" "${products[@]}")

printf '[stage-sources] mode=%s products=%s\n' "$source_mode" "${products[*]}"
case $source_mode in
    head)
        git -C "$root" archive HEAD "${paths[@]}" | tar -x -C "$stage"
        ;;
    tree)
        git -C "$root" ls-files -z -co --exclude-standard -- "${paths[@]}" |
            tar -C "$root" --null -T - -cf - | tar -x -C "$stage"
        ;;
esac

for product in "${products[@]}"; do
    case $product in
        ulix|winetong)
            for source in DesktopIme DesktopResize; do
                install -D -m 0644 "$stage/runtime/frontend/arkts/$source.ets" \
                    "$stage/$product/entry/src/main/ets/service/$source.ets"
            done
            ;;
    esac
done

# Each product declares the shared exports in its own Index.d.ts. A call of
# another argument count is refused with EINVAL on the device, after the
# guest is already running: refuse the declaration while the sources stage.
for product in "${products[@]}"; do
    declarations=("$stage/$product"/entry/src/main/cpp/types/*/Index.d.ts)
    [[ -f ${declarations[0]} ]] ||
        fail "no ArkTS declaration of the native library in $product/entry/src/main/cpp/types"
    python3 -B "$root/runtime/frontend/check-declarations.py" \
        "$stage/runtime/frontend/native_frontend.cpp" "${declarations[@]}"
done

if [[ -n $(git -C "$root" status --porcelain -- "${paths[@]}") ]]; then
    printf 'dirty\n' > "$stage/source-state.txt"
else
    printf 'clean\n' > "$stage/source-state.txt"
fi
git -C "$root" rev-parse HEAD > "$stage/source-revision.txt"
printf '[stage-sources] revision=%s state=%s\n' \
    "$(cat "$stage/source-revision.txt")" "$(cat "$stage/source-state.txt")"
