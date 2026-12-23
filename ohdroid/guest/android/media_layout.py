# SPDX-License-Identifier: GPL-2.0-or-later
"""Raw disk verification shared by the Ohdroid Android media builders."""

import hashlib
import json
import subprocess


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def partition_digest(source, partition, output=None):
    source.seek(partition["start_bytes"])
    remaining = partition["size_bytes"]
    checksum = hashlib.sha256()
    while remaining:
        block = source.read(min(1024 * 1024, remaining))
        require(block, f"truncated partition {partition['name']}")
        checksum.update(block)
        if output is not None:
            output.write(block)
        remaining -= len(block)
    return checksum.hexdigest()


def check_gpt(path, disk, sector):
    subprocess.run(["sfdisk", "--verify", str(path)], check=True, stdout=subprocess.DEVNULL)
    report = subprocess.check_output(["sfdisk", "--json", str(path)])
    actual = json.loads(report)["partitiontable"]
    require(actual["label"] == "gpt" and actual["id"].lower() == disk["disk_guid"].lower()
            and actual["sectorsize"] == sector, f"{path.name} GPT header")
    require(len(actual["partitions"]) == len(disk["partitions"]), f"{path.name} partition count")
    for actual_partition, expected in zip(actual["partitions"], disk["partitions"]):
        require(actual_partition["name"] == expected["name"]
                and actual_partition["start"] * sector == expected["start_bytes"]
                and actual_partition["size"] * sector == expected["size_bytes"]
                and actual_partition["type"].lower() == expected["type_guid"].lower()
                and actual_partition["uuid"].lower() == expected["unique_guid"].lower(),
                f"{path.name} GPT mismatch at {expected['name']}")


def layout(media):
    return json.loads((media / "guest/partition-layout.json").read_text())


def verify_branding(base, branded, system_sha256):
    """Verify the branded disk and the permitted partition deltas: product and
    the system locale, whose new content is pinned by the caller."""
    original = layout(base)
    variant = layout(branded)
    parent_disk, variant_disk = original["system_disk"], variant["system_disk"]
    image = branded / "android-system.img"
    require(original["data_disk"] == variant["data_disk"]
            and original["sector_size"] == variant["sector_size"]
            and parent_disk["disk_guid"] == variant_disk["disk_guid"],
            "branding changed the Android disk contract")
    parents = {part["name"]: part for part in parent_disk["partitions"]}
    variants = {part["name"]: part for part in variant_disk["partitions"]}
    require(parents.keys() == variants.keys()
            and len(parents) == len(parent_disk["partitions"]) == len(variant_disk["partitions"]),
            "branding changed the partition inventory")
    require(image.stat().st_size == variant_disk["size_bytes"], "branded disk size")
    check_gpt(image, variant_disk, variant["sector_size"])
    with image.open("rb") as source:
        for name, part in variants.items():
            parent = parents[name]
            require(all(part[key] == parent[key] for key in ("type_guid", "unique_guid")),
                    f"branding changed the {name} GUIDs")
            require(partition_digest(source, part) == part["sha256"], f"branded {name} checksum")
            if name == "system":
                require(all(part[key] == parent[key] for key in ("image_bytes", "size_bytes")),
                        "branding changed the system partition geometry")
                require(part["sha256"] == system_sha256 and part["sha256"] != parent["sha256"],
                        "branded system partition is not the expected one")
            elif name != "product":
                require(all(part[key] == parent[key] for key in ("image_bytes", "size_bytes", "sha256")),
                        f"branding changed the {name} partition")
    require(variants["product"]["sha256"] != parents["product"]["sha256"], "no branded product partition")
    require(digest(image) == variant_disk["sha256"], "branded disk checksum")
    return parent_disk["sha256"], variant_disk["sha256"]
