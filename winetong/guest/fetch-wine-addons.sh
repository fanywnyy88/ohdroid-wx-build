#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Fetches the Wine 11.0 add-on installers into a cache directory.
#
# Usage (repo root):
#   bash winetong/guest/fetch-wine-addons.sh CACHE_DIR
#
# The versions, file names and SHA-256 values come from Wine 11.0's
# dlls/appwiz.cpl/addons.c and match the names compiled into the guest's
# appwiz.cpl. Wine looks for the MSIs under /usr/share/wine/{gecko,mono}/ and
# installs them into the prefix on first use; when the file is absent it opens
# the "Wine Gecko Installer" download dialog instead.
#
# CACHE_DIR receives gecko/ and mono/ subdirectories plus a SHA256SUMS file
# whose paths match the guest layout. An existing file that still matches its
# hash is reused, so a re-run after an interrupted download only fetches the
# missing bytes. curl honours the usual proxy environment variables.
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s CACHE_DIR\n' "$0" >&2
    exit 2
fi

out=$1
command -v curl >/dev/null || {
    printf 'curl is required to fetch the Wine add-ons\n' >&2
    exit 2
}

fetch_addon() {
    local subdir=$1 name=$2 url=$3 sha=$4
    local dir="$out/$subdir" file="$out/$subdir/$name" part="$out/$subdir/$name.part"
    mkdir -p -- "$dir"
    if [[ -f $file ]] && printf '%s  %s\n' "$sha" "$file" | sha256sum -c - >/dev/null 2>&1; then
        printf '[wine-addons] cached %s/%s\n' "$subdir" "$name"
        return
    fi
    printf '[wine-addons] fetching %s/%s\n' "$subdir" "$name"
    if [[ -f $part ]]; then
        curl -fsSL --retry 3 --retry-delay 2 -C - -o "$part" "$url" || {
            rm -f -- "$part"
            curl -fsSL --retry 3 --retry-delay 2 -o "$part" "$url"
        }
    else
        curl -fsSL --retry 3 --retry-delay 2 -o "$part" "$url"
    fi
    printf '%s  %s\n' "$sha" "$part" | sha256sum -c -
    mv -f -- "$part" "$file"
}

# The guest's 64-bit and 32-bit appwiz.cpl request different Gecko names, and
# both PE32+ and PE32 programs run in the product. Mono carries one x86 MSI
# for both architectures.
fetch_addon gecko wine-gecko-2.47.4-x86.msi \
    https://dl.winehq.org/wine/wine-gecko/2.47.4/wine-gecko-2.47.4-x86.msi \
    26cecc47706b091908f7f814bddb074c61beb8063318e9efc5a7f789857793d6
fetch_addon gecko wine-gecko-2.47.4-x86_64.msi \
    https://dl.winehq.org/wine/wine-gecko/2.47.4/wine-gecko-2.47.4-x86_64.msi \
    e590b7d988a32d6aa4cf1d8aa3aa3d33766fdd4cf4c89c2dcc2095ecb28d066f
fetch_addon mono wine-mono-10.4.1-x86.msi \
    https://dl.winehq.org/wine/wine-mono/10.4.1/wine-mono-10.4.1-x86.msi \
    071f4b2887e1c97a11d791ff3d65be9429eed6dec4c2708888bfd546ba358e23

(
    cd "$out"
    printf '%s\n' \
        '26cecc47706b091908f7f814bddb074c61beb8063318e9efc5a7f789857793d6  gecko/wine-gecko-2.47.4-x86.msi' \
        'e590b7d988a32d6aa4cf1d8aa3aa3d33766fdd4cf4c89c2dcc2095ecb28d066f  gecko/wine-gecko-2.47.4-x86_64.msi' \
        '071f4b2887e1c97a11d791ff3d65be9429eed6dec4c2708888bfd546ba358e23  mono/wine-mono-10.4.1-x86.msi' \
        > SHA256SUMS
    sha256sum -c SHA256SUMS
)
printf '[wine-addons] ready: %s\n' "$out"
