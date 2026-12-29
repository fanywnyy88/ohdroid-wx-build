#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Derive the Ohdroid product partition from verified Kernarium Android media."""

import argparse
import base64
import io
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import uuid
from xml.etree import ElementTree

from media_layout import digest, layout, partition_digest, require, verify_branding


ROOT = Path(__file__).resolve().parents[3]
ASSETS = Path(__file__).with_name("branding")
CONNECTIVITY_ASSETS = ASSETS / "connectivity"
ANDROID = "android/lineage-24"
WIZARD = (f"{ANDROID}/overlay/overlay/packages/apps/SetupWizard/app/src/main/res")
STOCK_OVERLAY = "/overlay/LineageSetupWizard__lineage_andarium__auto_generated_rro_product.apk"
WIZARD_APK = "/priv-app/LineageSetupWizard/LineageSetupWizard.apk"
NETWORK_STACK_APK = "/system/priv-app/NetworkStack/NetworkStack.apk"
BUILD_PROP = "etc/build.prop"
SYSTEM_BUILD_PROP = "system/build.prop"
PRODUCT_LOCALE = "zh-Hans-CN"
TOOLS = {"aapt2", "apksigner", "mkfs.erofs", "dump.erofs", "fsck.erofs"}


def pinned_file(kernarium, revision, name):
    return subprocess.check_output(["git", "-C", kernarium, "show", f"{revision}:{name}"])


def copy_images(base, work):
    disk = layout(base)["system_disk"]
    original = base / "android-system.img"
    require(digest(original) == disk["sha256"], "base system disk checksum")
    images = work / "partitions"
    images.mkdir()
    with original.open("rb") as source:
        for part in disk["partitions"]:
            with (images / (part["name"] + ".img")).open("wb") as output:
                require(partition_digest(source, part, output) == part["sha256"],
                        f"base {part['name']} checksum")
    return images


def erofs_file(dump, partition, path):
    result = subprocess.run([dump, "--cat", f"--path={path}", partition], capture_output=True, check=True)
    require(result.stdout and not result.stderr, f"cannot read {path} from {partition.name}")
    return result.stdout


def write_strings(archive, resources):
    # Use the pinned upstream translations and change only the product name.
    with tarfile.open(fileobj=io.BytesIO(archive)) as package:
        for entry in package:
            if not re.fullmatch(re.escape(WIZARD) + r"/values[^/]*/strings.xml", entry.name):
                continue
            xml = package.extractfile(entry).read().decode()
            target = resources / Path(entry.name).parent.name / "strings.xml"
            target.parent.mkdir()
            target.write_text(xml.replace("Andarium", "Ohdroid"))


def write_art(resources):
    drawables = resources / "drawable-nodpi"
    raw = resources / "raw"
    drawables.mkdir()
    raw.mkdir()
    icon = ROOT / "ohdroid/AppScope/resources/base/media/ohdroid_icon.png"
    shutil.copyfile(icon, drawables / "logo.png")
    image = base64.b64encode(icon.read_bytes()).decode()
    # The first-run animation uses the same artwork as the app icon.
    welcome = {
        "v": "5.7.0", "nm": "Ohdroid", "w": 512, "h": 260, "fr": 60, "ip": 0, "op": 150,
        "assets": [{"id": "logo", "w": 1024, "h": 1024, "u": "",
                    "p": "data:image/png;base64," + image, "e": 1}],
        "layers": [{"ty": 2, "ind": 1, "refId": "logo", "ip": 0, "op": 150, "st": 0,
                    "ks": {"a": {"k": [512, 512, 0]}, "p": {"k": [256, 130, 0]},
                           "s": {"k": [21, 21, 100]}, "r": {"k": 0},
                           "o": {"a": 1, "k": [{"t": 0, "s": [0], "e": [100],
                                                "o": {"x": [0.25], "y": [0.5]},
                                                "i": {"x": [0.75], "y": [1]}},
                                               {"t": 24, "s": [100]}]}}}],
    }
    (raw / "lottie_welcome.json").write_text(json.dumps(welcome, separators=(",", ":")))


def package_overlay(manifest, res, framework, tools, config, signed):
    aapt = tools["aapt2"]
    compiled = signed.with_suffix(".zip")
    unsigned = signed.with_suffix(".unsigned.apk")
    subprocess.run([aapt, "compile", "--dir", res, "-o", compiled], check=True)
    subprocess.run([aapt, "link", "-I", framework, "--manifest", manifest,
                    "--no-resource-deduping", "--no-resource-removal", "-o", unsigned, compiled], check=True)
    signer = config["apksigner"]
    subprocess.run([*signer, "sign", "--key", config["key"], "--cert", config["cert"],
                    "--v1-signing-enabled", "false", "--v3-signing-enabled", "false",
                    "--v4-signing-enabled", "false", "--out", signed, unsigned], check=True)
    subprocess.run([*signer, "verify", signed], check=True)


def build_overlays(kernarium, revision, images, tools, config, work):
    dump, aapt = tools["dump.erofs"], tools["aapt2"]
    # The pinned product uses a static overlay without OverlayConfig.
    erofs_file(dump, images / "product.img", STOCK_OVERLAY)
    entries = subprocess.check_output([dump, "--ls", "--path=/overlay", images / "product.img"], text=True)
    require(not re.search(r"(?m)^\s*\d+\s+2\s+config$", entries),
            "review product overlay ordering for this Android release")
    target = work / "SetupWizard.apk"
    target.write_bytes(erofs_file(dump, images / "system_ext.img", WIZARD_APK))
    require(not subprocess.check_output([aapt, "dump", "overlayable", target]).strip(),
            "review Setup Wizard resource overlay policy for this Android release")
    table = subprocess.check_output([aapt, "dump", "resources", target], text=True)
    mapping = ElementTree.parse(ASSETS / "res/xml/branding.xml")
    names = set(re.findall(r"^\s*resource 0x[0-9a-f]+ (\S+)", table, re.MULTILINE))
    require(all(item.attrib["target"] in names for item in mapping.getroot()),
            "a Setup Wizard branding resource was removed")
    framework = work / "framework-res.apk"
    framework.write_bytes(erofs_file(dump, images / "system.img", "/system/framework/framework-res.apk"))
    res = work / "res"
    shutil.copytree(ASSETS / "res", res)
    archive = subprocess.check_output(["git", "-C", kernarium, "archive", revision, WIZARD])
    write_strings(archive, res)
    write_art(res)
    branding = work / "OhdroidSetupBranding.apk"
    package_overlay(ASSETS / "AndroidManifest.xml", res, framework, tools, config, branding)

    network = work / "NetworkStack.apk"
    network.write_bytes(erofs_file(dump, images / "system.img", NETWORK_STACK_APK))
    policy = subprocess.check_output([aapt, "dump", "overlayable", network], text=True)
    res = CONNECTIVITY_ASSETS / "res"
    mapping = ElementTree.parse(res / "xml/probes.xml")
    targets = {item.attrib["target"] for item in mapping.getroot()}
    require('name="NetworkStackConfig"' in policy and re.search(r'policies="[^"\n]*\bproduct\b', policy)
            and targets.issubset(policy.split()),
            "review the NetworkStack connectivity overlay policy for this Android release")
    connectivity = work / "OhdroidConnectivity.apk"
    package_overlay(CONNECTIVITY_ASSETS / "AndroidManifest.xml", res, framework, tools, config, connectivity)
    return branding, connectivity


def brand_product(images, tools, overlays, work):
    product = images / "product.img"
    properties = erofs_file(tools["dump.erofs"], product, "/" + BUILD_PROP).decode()
    for field, old, new in (("brand", "Andarium", "Ohdroid"),
                            ("model", "Andarium Virtual Device", "Ohdroid Virtual Device")):
        prefix = f"ro.product.product.{field}="
        properties, count = re.subn(rf"(?m)^{re.escape(prefix + old)}$", prefix + new, properties)
        require(count == 1, f"unexpected base Android {field}")
    # On first boot the product source wins, so the locale has to be written
    # here as well as in the system partition.
    properties, count = re.subn(rf"(?m)^ro\.product\.locale=.*$",
                                f"ro.product.locale={PRODUCT_LOCALE}", properties)
    require(count == 1, "unexpected base Android locale")
    tree, rebuilt = work / "product-tree", work / "brand-product.img"
    prop = work / "build.prop"
    prop.write_text(properties)
    overlay_digests = "/".join(digest(overlay) for overlay in overlays)
    fs_uuid = uuid.uuid5(uuid.NAMESPACE_URL, f"ohdroid/product/{digest(product)}/{overlay_digests}")
    # Extract as root so the Android owners, modes and security xattrs survive
    # onto the build filesystem. Then let mkfs import those same attributes.
    privileged = [] if os.geteuid() == 0 else ["sudo", "-n", "--"]
    tree.mkdir()
    try:
        subprocess.run([*privileged, tools["fsck.erofs"], f"--extract={tree}", "--preserve", "--xattrs",
                        product], check=True)
        stock = tree / STOCK_OVERLAY.lstrip("/")
        label = subprocess.check_output([*privileged, "getfattr", "--only-values", "-n",
                                         "security.selinux", stock])
        require(label.rstrip(b"\0") == b"u:object_r:system_file:s0",
                "the build filesystem did not preserve SELinux labels")
        for overlay in overlays:
            target = tree / "overlay" / overlay.name
            subprocess.run([*privileged, "install", "-m", "0644", overlay, target], check=True)
            subprocess.run([*privileged, "cp", "--attributes-only", "--preserve=xattr", stock,
                            target], check=True)
        subprocess.run([*privileged, "cp", prop, tree / BUILD_PROP], check=True)
        subprocess.run([*privileged, tools["mkfs.erofs"], "-T1230768000", "-U", str(fs_uuid),
                        "-zzstd,15", "-C16384", rebuilt, tree], check=True)
    finally:
        subprocess.run([*privileged, "rm", "-rf", "--", tree], check=True)
    rebuilt.replace(product)
    subprocess.run([tools["fsck.erofs"], product], check=True)
    for overlay in overlays:
        require(erofs_file(tools["dump.erofs"], product, f"/overlay/{overlay.name}") == overlay.read_bytes(),
                f"{overlay.name} did not survive EROFS assembly")
    require(erofs_file(tools["dump.erofs"], product, "/" + BUILD_PROP) == properties.encode(),
            "product properties did not survive EROFS assembly")


def brand_system(images, tools, work):
    """Set the guest's first-boot locale in the read-only system partition."""
    system = images / "system.img"
    original_size = system.stat().st_size
    tree, rebuilt, local = work / "system-tree", work / "brand-system.img", work / "system-build.prop"
    privileged = [] if os.geteuid() == 0 else ["sudo", "-n", "--"]
    tree.mkdir()
    try:
        subprocess.run([*privileged, tools["fsck.erofs"], f"--extract={tree}", "--preserve", "--xattrs",
                        system], check=True)
        prop = tree / SYSTEM_BUILD_PROP
        label = subprocess.check_output([*privileged, "getfattr", "--only-values", "-n",
                                         "security.selinux", prop]).rstrip(b"\0")
        original = subprocess.check_output([*privileged, "cat", prop])
        patched, count = re.subn(rb"(?m)^ro\.product\.locale=.*$",
                                 f"ro.product.locale={PRODUCT_LOCALE}".encode(), original)
        require(count == 1, "unexpected base system locale")
        local.write_bytes(patched)
        # cp truncates the stock inode; restore the SELinux label in case the
        # copy does not carry it across.
        subprocess.run([*privileged, "cp", local, prop], check=True)
        subprocess.run([*privileged, "setfattr", "-n", "security.selinux", "-v",
                        label.decode(), prop], check=True)
        fs_uuid = uuid.uuid5(uuid.NAMESPACE_URL, f"ohdroid/system/{digest(system)}/{PRODUCT_LOCALE}")
        subprocess.run([*privileged, tools["mkfs.erofs"], "-T1230768000", "-U", str(fs_uuid),
                        "-zzstd,15", "-C16384", rebuilt, tree], check=True)
    finally:
        subprocess.run([*privileged, "rm", "-rf", "--", tree], check=True)
    require(rebuilt.stat().st_size <= original_size, "the branded system image outgrew its partition")
    subprocess.run([*privileged, "truncate", "-s", str(original_size), str(rebuilt)], check=True)
    rebuilt.replace(system)
    subprocess.run([tools["fsck.erofs"], system], check=True)
    require(erofs_file(tools["dump.erofs"], system, "/" + SYSTEM_BUILD_PROP) == patched,
            "the system locale did not survive EROFS assembly")
    return digest(system)


def prepare(kernarium, base, output, config):
    require(not output.exists(), f"branding output already exists: {output}")
    require(isinstance(config["apksigner"], list) and config["apksigner"], "apksigner must be an argv array")
    tools = {name: shutil.which(config.get(name, name)) for name in TOOLS - {"apksigner"}}
    require(all(tools.values()), "need aapt2 and EROFS mkfs, dump and fsck tools")
    revision = (ROOT / "kernel/mainline-6.18/kernarium.rev").read_text().strip()
    with tempfile.TemporaryDirectory(prefix=".branding-", dir=output.parent) as directory:
        work = Path(directory)
        images = copy_images(base, work)
        overlays = build_overlays(kernarium, revision, images, tools, config, work)
        brand_product(images, tools, overlays, work)
        system_digest = brand_system(images, tools, work)
        disk_tool = work / "ubd-disk.py"
        policy = work / "disk-policy.json"
        disk_tool.write_bytes(pinned_file(kernarium, revision, f"{ANDROID}/tools/ubd-disk.py"))
        policy.write_bytes(pinned_file(kernarium, revision, f"{ANDROID}/support/image/disk-policy.json"))
        result = work / "media"
        subprocess.run([sys.executable, "-B", disk_tool, "assemble", "--policy", policy,
                        "--images-dir", images, "--output-dir", result / "guest"], check=True)
        (result / "guest/system.img").rename(result / "android-system.img")
        parent, branded = verify_branding(base, result, system_digest)
        (result / "system.sha256").write_text(system_digest + "\n")
        (result / "android-system.img").chmod(0o444)
        # A trimmed base is still the same r39 userland, so old snapshots that
        # the compatibility table accepts for the untrimmed base stay usable.
        snapshot_base = parent
        trim_report = base / "trim-report.json"
        if trim_report.is_file():
            snapshot_base = json.loads(trim_report.read_text())["base_sha256"]
            require(isinstance(snapshot_base, str) and len(snapshot_base) == 64
                    and all(c in "0123456789abcdef" for c in snapshot_base),
                    "trim report has no base digest")
        (result / "snapshot-base.sha256").write_text(f"{branded} {snapshot_base}\n")
        result.rename(output)
    print(f"ANDROID_BRANDING_CHECK=pass base={parent} system={branded}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernarium", type=Path)
    parser.add_argument("base", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("config", type=Path)
    args = parser.parse_args()
    try:
        prepare(args.kernarium, args.base, args.output, json.loads(args.config.read_text()))
    except (KeyError, ValueError, OSError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
