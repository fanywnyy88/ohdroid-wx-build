#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Render the Ohdroid app icon.

Requires: Pillow 10+.

Usage:
    python3 ohdroid/scripts/icon/make-icon.py

Writes the 1024x1024 launcher icon to
ohdroid/AppScope/resources/base/media/ohdroid_icon.png and inspection previews
(96 px, 48 px) to ohdroid/build/icon/. Re-running is deterministic: the ICC
profile timestamp is fixed and the geometry is drawn at 4x supersampling.

The store rejected the previous icon because it was the literal Android
robot and read as a system app. This mark keeps the app's two-eye face but
drops the robot's antennae and body: the head is a squared shape with a
semicircular top, drawn as the app's own mascot. The single head also states
that Ohdroid runs one virtual device, not several instances.
"""

from __future__ import annotations

import math
from io import BytesIO
from pathlib import Path

from PIL import Image, ImageChops, ImageCms, ImageDraw

CANVAS = 1024
SS = 4
SAFE_MARGIN = 0.12 * CANVAS
ARC_STEPS = 32

BACKGROUND = "#13181C"
MINT = "#A5EBCE"
INK = "#0B1210"

# The outer tile sits inside the safe margin; the head is centred in it.
TILE = (150, 150, 874, 874)
TILE_RADIUS = 205
HEAD = (290, 317, 734, 707)
HEAD_TOP_RADIUS = 222
HEAD_BOTTOM_RADIUS = 70
EYE_X = (418, 606)
EYE_Y = 500
EYE_RADIUS = 42


def srgb_bytes() -> bytes:
    profile = ImageCms.ImageCmsProfile(ImageCms.createProfile("sRGB"))
    data = bytearray(profile.tobytes())
    # LittleCMS stamps the current time into the ICC header. Normalize the
    # creation date so PNG bytes are identical across repeated runs.
    data[24:36] = bytes.fromhex("07e400010001000000000000")
    return bytes(data)


SRGB = srgb_bytes()


def hex_to_rgb(value: str) -> tuple[int, int, int]:
    value = value.lstrip("#")
    return tuple(int(value[i : i + 2], 16) for i in (0, 2, 4))


def head_points(box: tuple[int, int, int, int]) -> list[tuple[float, float]]:
    """A rounded square with a semicircular top and a flatter bottom."""
    x0, y0, x1, y1 = box
    points: list[tuple[float, float]] = []

    def arc(cx: float, cy: float, radius: float, start: float, end: float) -> None:
        for step in range(ARC_STEPS + 1):
            angle = math.radians(start + (end - start) * step / ARC_STEPS)
            points.append((cx + radius * math.cos(angle), cy + radius * math.sin(angle)))

    arc(x0 + HEAD_TOP_RADIUS, y0 + HEAD_TOP_RADIUS, HEAD_TOP_RADIUS, 180, 270)
    arc(x1 - HEAD_TOP_RADIUS, y0 + HEAD_TOP_RADIUS, HEAD_TOP_RADIUS, 270, 360)
    arc(x1 - HEAD_BOTTOM_RADIUS, y1 - HEAD_BOTTOM_RADIUS, HEAD_BOTTOM_RADIUS, 0, 90)
    arc(x0 + HEAD_BOTTOM_RADIUS, y1 - HEAD_BOTTOM_RADIUS, HEAD_BOTTOM_RADIUS, 90, 180)
    return points


def draw_icon() -> Image.Image:
    img = Image.new("RGB", (CANVAS * SS, CANVAS * SS), hex_to_rgb(BACKGROUND))
    draw = ImageDraw.Draw(img)
    draw.rounded_rectangle(
        tuple(value * SS for value in TILE),
        radius=TILE_RADIUS * SS,
        fill=hex_to_rgb(MINT),
    )
    draw.polygon(
        [(x * SS, y * SS) for x, y in head_points(HEAD)],
        fill=hex_to_rgb(INK),
    )
    for cx in EYE_X:
        draw.ellipse(
            ((cx - EYE_RADIUS) * SS, (EYE_Y - EYE_RADIUS) * SS,
             (cx + EYE_RADIUS) * SS, (EYE_Y + EYE_RADIUS) * SS),
            fill=hex_to_rgb(MINT),
        )
    return img.resize((CANVAS, CANVAS), Image.Resampling.LANCZOS)


def save_png(image: Image.Image, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(path, format="PNG", compress_level=9, icc_profile=SRGB)


def validate_icon(path: Path) -> tuple[tuple[int, int, int, int], str]:
    with Image.open(path) as im:
        im.load()
        assert im.format == "PNG", f"{path.name}: not PNG"
        assert im.size == (CANVAS, CANVAS), f"{path.name}: wrong size {im.size}"
        assert im.mode == "RGB", f"{path.name}: mode is {im.mode}, expected RGB"

        icc = im.info.get("icc_profile")
        assert icc, f"{path.name}: missing ICC profile"
        profile = ImageCms.ImageCmsProfile(BytesIO(icc))
        description = ImageCms.getProfileDescription(profile).strip()
        assert "sRGB" in description, f"{path.name}: ICC profile is {description!r}"

        bg = hex_to_rgb(BACKGROUND)
        assert im.getpixel((0, 0)) == bg, f"{path.name}: corner is not the background color"
        assert im.getpixel((CANVAS - 1, CANVAS - 1)) == bg, f"{path.name}: corner is not the background color"

        bg_img = Image.new("RGB", im.size, bg)
        bbox = ImageChops.difference(im, bg_img).getbbox()
        assert bbox is not None, f"{path.name}: icon has no artwork"
        for value in bbox:
            assert SAFE_MARGIN <= value <= CANVAS - SAFE_MARGIN, \
                f"{path.name}: artwork leaves the safe area: {bbox}"
        return bbox, description


def main() -> None:
    for key, value in (("background", BACKGROUND), ("mint", MINT), ("ink", INK)):
        print(f"{key:10s} {value}")
    final = draw_icon()
    root = Path(__file__).resolve().parents[2]
    out = root / "AppScope/resources/base/media/ohdroid_icon.png"
    save_png(final, out)
    bbox, description = validate_icon(out)
    print(f"wrote {out} bbox={bbox} icc={description}")
    preview_dir = root / "build/icon"
    for size in (96, 48):
        save_png(final.resize((size, size), Image.Resampling.LANCZOS),
                 preview_dir / f"ohdroid-icon-{size}.png")
    print(f"previews in {preview_dir}")


if __name__ == "__main__":
    main()
