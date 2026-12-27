#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify the pinned Kernarium Android release and prepare an OHOS first-stage instance."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile

from media_layout import check_gpt, digest, require

LOCK = Path(__file__).with_name("archive.sha256")
PIN = Path(__file__).with_name("microg.env")
ROOT = Path(__file__).resolve().parents[3]
REVISION = ROOT / "kernel/mainline-6.18/kernarium.rev"
GIB = 1024 ** 3
MAGISK_PACKAGE = "com.topjohnwu.magisk"
WECHAT_PACKAGE = "com.tencent.mm"
# Optional user-facing packages disabled for a WeChat-only boot. None are
# uninstalled: `pm disable-user --user 0` can be undone in Android and absent
# packages only log a warning. The list is applied once, after the installs.
WECHAT_DISABLE_DEFAULT = ",".join((
    "org.lineageos.setupwizard", "com.android.setupwizard",
    "org.lineageos.jelly", "org.lineageos.etar", "org.lineageos.aperture",
    "org.lineageos.snap", "org.lineageos.twelve", "org.lineageos.recorder",
    "org.lineageos.audiofx", "org.lineageos.updater",
    "com.android.browser", "com.android.chrome", "org.chromium.chrome",
    "com.android.calendar", "com.android.camera2", "com.android.contacts",
    "com.android.dialer", "com.android.messaging", "com.android.deskclock",
    "com.android.soundrecorder", "com.android.music", "com.android.gallery3d",
    "com.android.email", "com.android.quicksearchbox", "com.android.fmradio",
    "com.android.dreams.basic", "com.android.dreams.phototable",
    "com.android.wallpaper.livepicker",
))
FIXED_MEMBERS = {
    "release-manifest.json", "guest/partition-layout.json", "guest/system.img",
    "boot/kernel-command-line.txt", "support/fstab.uml",
}
# The release's root/ files are the only members outside that fixed set. The
# Magisk APK is the largest; a bound keeps a malformed archive from filling
# the build disk.
MAX_ROOT_MEMBER = 256 * 1024 * 1024


def read_partition(source, partition):
    source.seek(partition["start_bytes"])
    remaining = partition["size_bytes"]
    checksum = hashlib.sha256()
    while remaining:
        block = source.read(min(1024 * 1024, remaining))
        require(block, f"truncated partition {partition['name']}")
        checksum.update(block)
        remaining -= len(block)
    require(checksum.hexdigest() == partition["sha256"], f"{partition['name']} checksum")


def prepare_data(path, layout, sector, capacity):
    allowed = layout["capacity_gib"]
    require(allowed["minimum"] <= capacity <= allowed["maximum"], "unsupported data disk capacity")
    size = capacity * GIB
    with path.open("xb") as out:
        out.truncate(size)
    lines = ["label: gpt", f"label-id: {layout['disk_guid']}", "unit: sectors", ""]
    for partition in layout["partitions"]:
        start = partition["start_bytes"]
        if partition["size_bytes"] is None:
            partition["size_bytes"] = size - layout["trailing_free_bytes"] - start
        length = partition["size_bytes"]
        require(start % sector == length % sector == 0 and length > 0, "invalid partition geometry")
        lines.append(f"start={start // sector}, size={length // sector}, type={partition['type_guid']}, "
                     f"uuid={partition['unique_guid']}, name={partition['name']}")
    subprocess.run(["sfdisk", "--quiet", "--no-reread", "--no-tell-kernel", str(path)],
                   input="\n".join(lines) + "\n", text=True, check=True)
    check_gpt(path, layout, sector)


def check_file(path, hexdigest, size, label):
    require(path.is_file() and not path.is_symlink(), f"{label} is not a regular file: {path}")
    require(path.stat().st_size == int(size) and digest(path) == hexdigest,
            f"{label} checksum")


def pinned_file(kernarium, name):
    revision = REVISION.read_text().strip()
    return subprocess.check_output(["git", "-C", str(kernarium), "show", f"{revision}:{name}"])


def extract_archive(archive, output):
    expected, filename = LOCK.read_text().split()
    require(digest(archive) == expected, "Android release archive SHA-256 mismatch")
    prefix = filename.removesuffix(".tar.gz") + "/"
    found = set()
    with tarfile.open(archive, "r|gz") as package:
        for member in package:
            if not member.name.startswith(prefix):
                continue
            relative = member.name[len(prefix):]
            if relative in FIXED_MEMBERS:
                pass
            elif relative.rstrip("/") == "root":
                continue
            elif relative.startswith("root/"):
                parts = PurePosixPath(relative).parts
                require(len(parts) == 2 and parts[0] == "root" and parts[1] not in ("", ".", ".."),
                        f"unexpected release root member: {relative}")
                require(member.isfile() and member.size <= MAX_ROOT_MEMBER,
                        f"unexpected release root member: {relative}")
            else:
                continue
            require(member.isfile(), f"expected a regular file for {member.name}")
            target = output / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            with package.extractfile(member) as source, target.open("xb") as destination:
                shutil.copyfileobj(source, destination, 1024 * 1024)
            found.add(relative)
    missing = FIXED_MEMBERS - found
    require(not missing, f"missing Android release members {sorted(missing)}")
    return filename


def write_pinned_tools(kernarium, work):
    base = work / "verify"
    tools = base / "android/lineage-24/tools"
    metadata = base / "android/lineage-24/metadata"
    artifacts = base / "kernel/common/artifacts"
    for directory in (tools, metadata, artifacts):
        directory.mkdir(parents=True, exist_ok=True)
    for name in ("android_image.py", "magisk_image.py", "verify-magisk-boot.py"):
        (tools / name).write_bytes(pinned_file(kernarium, f"android/lineage-24/tools/{name}"))
    (metadata / "magisk.env").write_bytes(
        pinned_file(kernarium, "android/lineage-24/metadata/magisk.env"))
    (artifacts / "contract_checks.py").write_bytes(
        pinned_file(kernarium, "kernel/common/artifacts/contract_checks.py"))
    return tools


def verify_magisk(kernarium, work, image, apk, disk, layout):
    tools = write_pinned_tools(kernarium, work)
    subprocess.run([sys.executable, "-B", str(tools / "verify-magisk-boot.py"),
                    "--image", str(image), "--apk", str(apk), "--disk", str(disk),
                    "--layout", str(layout), "--pin", str(tools.parent / "metadata/magisk.env")],
                   check=True)
    return tools


def magisk_module(tools):
    sys.path.insert(0, str(tools))
    spec = importlib.util.spec_from_file_location("magisk_image", tools / "magisk_image.py")
    module = importlib.util.module_from_spec(spec)
    # dataclasses resolves a class's module through sys.modules while the
    # module executes, so the name has to be registered before exec_module.
    sys.modules["magisk_image"] = module
    spec.loader.exec_module(module)
    return module


def boot_ramdisk(module, image, label):
    def error(message):
        raise ValueError(message)
    _, ramdisk = module.boot_ramdisk(image, label, error)
    return module.decode_ramdisk(ramdisk, label, error)


def tools_from_config(path):
    config = json.loads(path.read_text())
    aapt2 = shutil.which(config.get("aapt2", ""))
    signer = config.get("apksigner")
    require(aapt2, "the tools config has no aapt2")
    require(isinstance(signer, list) and signer, "the tools config has no apksigner argv")
    return aapt2, signer


def badging(aapt2, apk):
    output = subprocess.check_output([aapt2, "dump", "badging", str(apk)],
                                     text=True, stderr=subprocess.DEVNULL)
    match = re.match(r"package: name='([^']+)' versionCode='([0-9]+)'", output)
    require(match is not None, f"cannot read {apk.name}'s package")
    return match.group(1), int(match.group(2))


def signer_digest(signer, apk):
    output = subprocess.check_output([*signer, "verify", "--print-certs", str(apk)],
                                     text=True, stderr=subprocess.DEVNULL)
    match = re.search(r"Signer #1 certificate SHA-256 digest: ([0-9a-f]{64})", output)
    require(match is not None, f"cannot read {apk.name}'s signer")
    return match.group(1)


def read_pin(path):
    values = {}
    for number, raw in enumerate(path.read_text().splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        key, separator, value = line.partition("=")
        require(separator and key and key not in values, f"{path}:{number}: malformed pin line")
        values[key] = value
    require(values.get("OHDROID_MICROG_SCHEMA") == "1", "unsupported microG pin schema")
    return values


def verify_microg(pin, directory, aapt2, signer):
    entries = []
    for role in ("SERVICES", "COMPANION"):
        asset = pin[f"OHDROID_MICROG_{role}_ASSET"]
        package = pin[f"OHDROID_MICROG_{role}_PACKAGE"]
        version = int(pin[f"OHDROID_MICROG_{role}_VERSION_CODE"])
        path = directory / asset
        check_file(path, pin[f"OHDROID_MICROG_{role}_SHA256"],
                   pin[f"OHDROID_MICROG_{role}_SIZE"], f"microG {role.lower()} APK")
        found = badging(aapt2, path)
        require(found == (package, version), f"microG {role.lower()} APK is {found[0]} {found[1]}")
        require(signer_digest(signer, path) == pin["OHDROID_MICROG_SIGNER_SHA256"],
                f"microG {role.lower()} APK is not signed by microG's release key")
        entries.append((asset, path, package, version, pin[f"OHDROID_MICROG_{role}_SHA256"]))
    return entries


def write_provision(output, root, magisk_apk, microg, pin, aapt2):
    package, version = badging(aapt2, magisk_apk)
    require((package, version) == (MAGISK_PACKAGE, int(root["magisk"]["version_code"])),
            "the Magisk APK does not match the release's root record")
    provision = output / "provision"
    provision.mkdir()
    magisk_name = magisk_apk.name
    apps = [{"apk": magisk_name, "label": "Magisk", "package": MAGISK_PACKAGE,
             "versionCode": version, "sha256": root["apk"]["sha256"], "root": True}]
    shutil.copyfile(magisk_apk, provision / magisk_name)
    for asset, path, package, version, checksum in microg:
        label = "microG Services" if package == "com.google.android.gms" else "microG Companion"
        apps.append({"apk": asset, "label": label, "package": package, "versionCode": version,
                     "sha256": checksum})
        shutil.copyfile(path, provision / asset)
    grants = [[pin["OHDROID_MICROG_SERVICES_PACKAGE"], permission]
              for permission in pin["OHDROID_MICROG_GRANTS"].split(",") if permission]
    bundle = "ohdroid-provision-" + hashlib.sha256(
        json.dumps(root, sort_keys=True).encode() + PIN.read_bytes()).hexdigest()[:32]
    manifest = {"schema": 2, "bundle": bundle, "apps": apps, "grants": grants}
    (provision / "provision.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def read_aapt2(tools_config):
    override = os.environ.get("OHDROID_AAPT2")
    if override:
        aapt2 = shutil.which(override) or (override if Path(override).is_file() else None)
    elif tools_config:
        aapt2 = tools_from_config(tools_config)[0]
    else:
        aapt2 = shutil.which("aapt2")
    require(aapt2, "aapt2 not found (set OHDROID_AAPT2 or install the Android SDK build-tools)")
    result = subprocess.run([aapt2, "version"], text=True, capture_output=True)
    version = result.stdout.strip() or result.stderr.strip()
    require(result.returncode == 0 and version,
            f"aapt2 version check failed: {result.stderr.strip() or result.stdout.strip()}")
    return aapt2


def write_wechat_provision(output, apk, aapt2, splits=()):
    """Write the WeChat-only rawfile/provision set for the first boot."""
    package, version = badging(aapt2, apk)
    require(package == WECHAT_PACKAGE, f"WeChat APK reports package {package}")
    names = [split.name for split in splits]
    require(len(set(names)) == len(names), "duplicate WeChat split names")
    require(all(name not in {"", "wechat.apk", "provision.json"} for name in names),
            "reserved WeChat split name")
    for split in splits:
        split_package, _ = badging(aapt2, split)
        require(split_package == WECHAT_PACKAGE,
                f"{split.name} reports package {split_package}")
    provision = output / "provision"
    provision.mkdir()
    shutil.copyfile(apk, provision / "wechat.apk")
    for split in splits:
        shutil.copyfile(split, provision / split.name)
    split_entries = [{"apk": split.name, "sha256": digest(split)} for split in splits]
    pieces = [apk, *splits]
    compile_filter = os.environ.get("OHDROID_WECHAT_COMPILE", "speed").strip()
    disable = [name.strip() for name in os.environ.get(
        "OHDROID_WECHAT_DISABLE", WECHAT_DISABLE_DEFAULT).split(",") if name.strip()]
    # The provisioning marker covers the whole recipe, not only the APK bytes:
    # changing the compile filter or the disable list re-runs provisioning once.
    bundle = "ohdroid-wechat-" + hashlib.sha256(
        json.dumps([[(path.name, digest(path)) for path in pieces], compile_filter, disable]).encode()).hexdigest()[:32]
    app_entry = {
        "apk": "wechat.apk",
        "splits": split_entries,
        "label": "微信",
        "package": package,
        "versionCode": version,
        "sha256": digest(apk),
        "component": "com.tencent.mm/com.tencent.mm.ui.LauncherUI",
        "launch": not os.environ.get("OHDROID_WECHAT_NO_LAUNCH"),
    }
    if compile_filter:
        app_entry["compile"] = compile_filter
    manifest = {
        "schema": 2,
        "bundle": bundle,
        "apps": [app_entry],
        "grants": [],
        "disable": disable,
    }
    (provision / "provision.json").write_text(json.dumps(manifest, indent=2) + "\n")
    return manifest


def prepare(archive, output, capacity, kernarium, microg_apks, tools_config,
            wechat_apk=None, wechat_splits=()):
    require(not output.exists(), f"media output already exists: {output}")
    output.mkdir(parents=True)
    filename = extract_archive(archive, output)
    manifest = json.loads((output / "release-manifest.json").read_text())
    # The release number and Android's build number are independent.
    release_directory = filename.removesuffix(".tar.gz")
    require(manifest["directory_name"] == release_directory,
            "Android release directory does not match the archive pin")
    android = manifest["android"]
    require({"arm64-v8a", "armeabi-v7a"}.issubset(android["abi_list"]),
            "Android release must support arm64-v8a and armeabi-v7a")
    layout = json.loads((output / "guest/partition-layout.json").read_text())
    require(layout["schema_version"] == 2 and layout["sector_size"] == 512, "unsupported Android layout")
    sector = layout["sector_size"]
    system = layout["system_disk"]
    base = output / "guest/system.img"
    require(base.stat().st_size == system["size_bytes"] and digest(base) == system["sha256"], "system disk hash")
    check_gpt(base, system, sector)
    init_boot = b""
    with base.open("rb") as source:
        for partition in system["partitions"]:
            read_partition(source, partition)
            if partition["name"] == "init_boot":
                source.seek(partition["start_bytes"])
                init_boot = source.read(partition["size_bytes"])
            if partition["name"] in {"system", "system_ext", "product", "vendor", "odm"}:
                source.seek(partition["start_bytes"] + 1024)
                require(source.read(4) == b"\xe2\xe1\xf5\xe0", f"{partition['name']} EROFS magic")
    require(init_boot, "missing init_boot partition")
    with tempfile.TemporaryDirectory(prefix=".media-", dir=output.parent) as directory:
        work = Path(directory)
        tools = write_pinned_tools(kernarium, work)
        module = magisk_module(tools)
        stock = boot_ramdisk(module, init_boot, "stock init_boot")
    require(stock.startswith(b"070701"), "the decoded initramfs is not newc")
    (output / "android-initramfs").write_bytes(stock)
    shutil.rmtree(output / "root", ignore_errors=True)
    base.rename(output / "android-system.img")
    (output / "android-system.img").chmod(0o444)
    (output / "boot/kernel-command-line.txt").rename(output / "android-cmdline.txt")
    prepare_data(output / "android-data.img", layout["data_disk"], sector, capacity)
    if wechat_apk is not None:
        write_wechat_provision(output, wechat_apk, read_aapt2(tools_config), wechat_splits)
    print(f"ANDROID_MEDIA_CHECK=pass release={manifest['release_id']} "
          f"build={android['build_number']} system={system['sha256']} "
          f"ramdisk=stock data_gib={capacity} provision={1 if wechat_apk is not None else 0}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--data-gib", type=int, default=8)
    parser.add_argument("--kernarium", type=Path, required=True)
    parser.add_argument("--microg-apks", type=Path)
    parser.add_argument("--tools-config", type=Path)
    parser.add_argument("--wechat-apk", type=Path)
    parser.add_argument("--wechat-split", type=Path, action="append", default=[])
    args = parser.parse_args()
    try:
        prepare(args.archive, args.output, args.data_gib, args.kernarium,
                args.microg_apks, args.tools_config,
                args.wechat_apk, args.wechat_split)
    except (KeyError, ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
