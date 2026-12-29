#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify a published Kernarium AOT artifact and bind it to prepared Ohdroid media."""
import argparse
import io
import json
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

from media_layout import layout, require, verify_branding

# The trim profile only deletes whole app directories below these roots.
# prepare-trim.py scans exactly these locations, so an AOT input that is not
# below one of them cannot be changed by trimming.
TRIM_APP_ROOTS = (
    "/system/app/", "/system/priv-app/",
    "/system_ext/app/", "/system_ext/priv-app/",
    "/product/app/", "/product/priv-app/",
)


def bytes_initializer(hex_digest):
    return "{" + ", ".join(f"0x{byte:02x}" for byte in bytes.fromhex(hex_digest)) + "}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernarium", type=Path)
    parser.add_argument("artifact", type=Path)
    parser.add_argument("media", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--branded-media", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    revision = (root / "kernel/mainline-6.18/kernarium.rev").read_text().strip()
    accepted = "android/lineage-24/metadata/accepted-aot.env"
    snapshot = subprocess.check_output([
        "git", "-C", args.kernarium, "archive", revision, "tools/aot", accepted,
        "tests/unit/arm64/a64_instruction_decode_partitions.tsv",
        "darwin/cpu/arm64/layout/assembly_offsets.h",
    ])
    artifact = json.loads((args.artifact / "artifact.json").read_text())
    release = artifact["release"]
    media = layout(args.media)["system_disk"]
    media_system = next(
        part["sha256"] for part in media["partitions"] if part["name"] == "system")
    # A WeChat-only trim removes app APKs from system/product/system_ext. That
    # changes the disk and system digests, but not the libraries the artifact
    # rewrites. Keep the accepted artifact as the integrity authority and only
    # skip the release identity match when trimming is the reason it differs.
    trimmed_system = media_system != release["system_partition_sha256"]
    if trimmed_system:
        require((args.media / "trim-report.json").is_file(),
                "system differs from the AOT release without a trim report")
        inputs = artifact["libraries"]["library"] + artifact["libraries"]["boot"]
        for path in inputs:
            require(not any(path.startswith(root) for root in TRIM_APP_ROOTS),
                    f"trimmed app directory holds an AOT input: {path}")
        print(f"OHDROID_AOT_RELEASE=trimmed artifact={release['release_id']} "
              f"artifact_system={release['system_partition_sha256']} "
              f"media_system={media_system}")
    with tempfile.TemporaryDirectory(prefix="ohdroid-aot-tools-") as directory:
        tools = Path(directory)
        with tarfile.open(fileobj=io.BytesIO(snapshot), mode="r:") as archive:
            archive.extractall(tools, filter="data")
        verify = [
            sys.executable, "-B", tools / "tools/aot/release_artifact.py", "verify",
            "--artifact", args.artifact, "--accepted", tools / accepted,
        ]
        if not trimmed_system:
            verify[6:6] = ["--release", args.media]
        subprocess.run(verify, check=True)

    disk = layout(args.media)["system_disk"]["sha256"]
    if args.branded_media is not None:
        paths = artifact["libraries"]["library"] + artifact["libraries"]["boot"]
        # The verified generator extracts these three roots from the system and
        # vendor partitions. Branding rewrites only product and the system
        # locale, so the listed library files keep their bytes. APEX payloads
        # come from /system/apex.
        require(all(path.startswith(("/system/", "/vendor/", "/apex/")) for path in paths),
                "the AOT artifact reads a partition outside the Ohdroid branding contract")
        system_digest = (args.branded_media / "system.sha256").read_text().strip()
        base, disk = verify_branding(args.media, args.branded_media, system_digest)
        print(f"ANDROID_AOT_BRANDING_CHECK=pass base={base} system={disk}")
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "aot-release.h").write_text(
        "// Generated from the verified release and AOT artifact.\n"
        f"static constexpr char AotSystemDiskSha256[] = {json.dumps(disk)};\n"
        "static constexpr uml_ohos_aot_release AotRelease{\n"
        f'    {json.dumps(release["release_id"])},\n'
        f'    {bytes_initializer(release["release_manifest_sha256"])},\n'
        f'    {bytes_initializer(release["system_partition_sha256"])},\n'
        "};\n"
    )
    (args.output / "disk.sha256").write_text(disk + "\n")
    (args.output / "blob.sha256").write_text(artifact["blob"]["sha256"] + "\n")
    shutil.copyfile(args.artifact / "licences.json", args.output / "licences.json")


if __name__ == "__main__":
    main()
