#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Trim the prepared Kernarium Android disk for the WeChat-only profile.

The profile lists package names to drop from the read-only system
partitions. Only APKs whose badging package name appears in the profile
(and is not protected) are removed; every other package is left alone.
The affected partitions are rebuilt with the same EROFS options the
release uses, then the disk is reassembled with the pinned Kernarium
assembler so guest/partition-layout.json keeps matching the disk.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from media_layout import check_gpt, digest, layout, partition_digest, require  # noqa: E402

ROOT = Path(__file__).resolve().parents[3]
REVISION = ROOT / "kernel/mainline-6.18/kernarium.rev"
ANDROID = "android/lineage-24"
APP_DIRS = (
    "system/app", "system/priv-app",
    "system_ext/app", "system_ext/priv-app",
    "product/app", "product/priv-app",
)
# Never remove a package another system component needs at boot.
PROTECTED_EXACT = {
    "com.android.systemui", "com.android.settings", "com.android.launcher3",
    "com.android.launcher", "com.android.quickstep", "com.android.webview",
    "com.google.android.webview", "com.android.packageinstaller",
    "com.google.android.packageinstaller", "com.android.permissioncontroller",
    "com.google.android.permissioncontroller", "com.android.documentsui",
    "com.android.phone", "com.android.server.telecom", "com.android.shell",
    "com.android.inputmethod.latin", "com.android.bluetooth", "com.android.nfc",
    "com.android.se", "com.android.keychain", "com.android.certinstaller",
    "com.android.mtp", "com.android.localtransport", "com.android.externalstorage",
    "com.android.mediaprovider", "com.android.networkstack.tethering",
    "com.android.tethering", "com.android.cellbroadcastreceiver",
    "com.android.cellbroadcastservice", "com.android.stk",
}
PROTECTED_PREFIX = (
    "com.android.providers.", "com.android.networkstack",
    "com.android.telephony.",
)


def pinned(kernarium, name):
    revision = REVISION.read_text().strip()
    return subprocess.check_output(["git", "-C", str(kernarium), "show", f"{revision}:{name}"])


def read_profile(path):
    profile = json.loads(Path(path).read_text())
    require(profile.get("schema") == 1, "unsupported trim profile schema")
    require(isinstance(profile.get("partitions"), list) and profile["partitions"],
            "trim profile has no partitions")
    require(isinstance(profile.get("remove_packages"), list), "trim profile has no package list")
    return profile


def badging_package(aapt2, apk):
    result = subprocess.run([aapt2, "dump", "badging", str(apk)],
                            capture_output=True, text=True)
    if result.returncode != 0:
        return None
    match = re.match(r"package: name='([^']+)'", result.stdout)
    return match.group(1) if match else None


def protected(package, profile):
    return (package in PROTECTED_EXACT
            or package.startswith(PROTECTED_PREFIX)
            or package in set(profile.get("protected_packages", [])))


def trim_partition(name, image, profile, aapt2, work):
    tree = work / ("tree-" + name)
    tree.mkdir()
    subprocess.run(["fsck.erofs", f"--extract={tree}", "--preserve", "--xattrs", str(image)],
                   check=True)
    removed = []
    removed_paths = []
    seen = []
    for relative in APP_DIRS:
        root = tree / relative
        if not root.is_dir():
            continue
        for apk in sorted(root.rglob("*.apk")):
            package = badging_package(aapt2, apk)
            if package is None:
                continue
            seen.append(package)
            if package not in profile["remove_packages"]:
                continue
            if protected(package, profile):
                continue
            parent = apk.parent
            target = parent if parent.parent.name in ("app", "priv-app") else apk
            removed_paths.append("/" + target.relative_to(tree).as_posix())
            if target.is_dir() and not target.is_symlink():
                shutil.rmtree(target)
            else:
                target.unlink()
            removed.append(package)
    for relative in profile.get("remove_paths", []):
        target = tree / relative
        if target.is_symlink():
            target.unlink()
            removed.append(relative)
            removed_paths.append("/" + str(relative).lstrip("/"))
        elif target.is_dir():
            shutil.rmtree(target)
            removed.append(relative)
            removed_paths.append("/" + str(relative).lstrip("/"))
        elif target.exists():
            target.unlink()
            removed.append(relative)
            removed_paths.append("/" + str(relative).lstrip("/"))
    removed = sorted(set(removed))
    if removed:
        rebuilt = work / (name + ".trimmed")
        identity = json.dumps(profile, sort_keys=True)
        fs_uuid = uuid.uuid5(uuid.NAMESPACE_URL,
                             f"ohdroid-trim/{name}/{digest(image)}/{identity}")
        subprocess.run(["mkfs.erofs", "-T1230768000", "-U", str(fs_uuid), "-zzstd,15", "-C16384",
                        str(rebuilt), str(tree)], check=True)
        rebuilt.replace(image)
        subprocess.run(["fsck.erofs", str(image)], check=True)
    shutil.rmtree(tree)
    return removed, sorted(set(removed_paths)), sorted(set(seen))


def prepare(profile_path, media, kernarium, aapt2_arg):
    require(os.geteuid() == 0, "prepare-trim.py needs root for EROFS ownership/xattrs")
    profile = read_profile(profile_path)
    media = Path(media).resolve()
    aapt2 = aapt2_arg or os.environ.get("OHDROID_AAPT2") or shutil.which("aapt2") or ""
    found = (shutil.which(aapt2) if aapt2 else None) or (aapt2 if aapt2 and Path(aapt2).is_file() else "")
    require(bool(found), f"aapt2 not found (pass --aapt2 or set OHDROID_AAPT2): {aapt2}")
    aapt2 = found
    disk = layout(media)["system_disk"]
    base_sha256 = disk["sha256"]
    image = media / "android-system.img"
    require(image.is_file() and image.stat().st_size == disk["size_bytes"]
            and digest(image) == disk["sha256"], "system disk does not match its layout")
    check_gpt(image, disk, 512)
    with tempfile.TemporaryDirectory(prefix=".trim-", dir=media.parent) as directory:
        work = Path(directory)
        images = work / "images"
        images.mkdir()
        with image.open("rb") as source:
            for part in disk["partitions"]:
                with (images / (part["name"] + ".img")).open("wb") as output:
                    require(partition_digest(source, part, output) == part["sha256"],
                            f"base {part['name']} checksum")
        removed = []
        removed_paths = []
        for part in disk["partitions"]:
            if part["name"] not in profile["partitions"]:
                continue
            partition_removed, partition_paths, seen = trim_partition(
                part["name"], images / (part["name"] + ".img"), profile, aapt2, work)
            for entry in partition_removed:
                removed.append(f"{part['name']}:{entry}")
            removed_paths.extend(partition_paths)
            print(f"OHDROID_TRIM_SCAN {part['name']} count={len(seen)} packages={','.join(seen)}")
        if not removed:
            print("OHDROID_TRIM=empty removed=0 (no profile package matched)")
            return
        disk_tool = work / "ubd-disk.py"
        policy = work / "disk-policy.json"
        disk_tool.write_bytes(pinned(kernarium, f"{ANDROID}/tools/ubd-disk.py"))
        policy.write_bytes(pinned(kernarium, f"{ANDROID}/support/image/disk-policy.json"))
        result = work / "result"
        subprocess.run([sys.executable, "-B", str(disk_tool), "assemble", "--policy", str(policy),
                        "--images-dir", str(images), "--output-dir", str(result / "guest")],
                       check=True)
        rebuilt = result / "guest/system.img"
        rebuilt_layout = json.loads((result / "guest/partition-layout.json").read_text())
        check_gpt(rebuilt, rebuilt_layout["system_disk"], 512)
        before = image.stat().st_size
        image.chmod(0o644)
        image.unlink()
        shutil.move(str(rebuilt), image)
        image.chmod(0o444)
        shutil.copyfile(result / "guest/partition-layout.json",
                        media / "guest/partition-layout.json")
        report = {"profile": profile.get("name"), "removed": removed,
                  "removed_paths": sorted(set(removed_paths)),
                  "disk_before": before, "disk_after": image.stat().st_size,
                  "base_sha256": base_sha256, "sha256": digest(image)}
        (media / "trim-report.json").write_text(json.dumps(report, indent=2) + "\n")
        print(f"OHDROID_TRIM=pass removed={len(removed)} "
              f"disk_before={before} disk_after={report['disk_after']}")
        for entry in removed:
            print(f"trimmed {entry}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", type=Path, required=True)
    parser.add_argument("--kernarium", type=Path, required=True)
    parser.add_argument("--aapt2", default="")
    parser.add_argument("media", type=Path)
    args = parser.parse_args()
    try:
        prepare(args.profile, args.media, args.kernarium, args.aapt2)
    except (KeyError, ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
