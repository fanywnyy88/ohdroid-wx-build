#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Render the Ulix app icon (Tux peeking over a window).

Requires: Pillow 10+.

Usage:
    python3 ulix/scripts/icon/make-icon.py

Writes the 1024x1024 launcher icon to
ulix/AppScope/resources/base/media/ulix_icon.png and inspection previews
(96 px, 48 px) to ulix/build/icon/. Re-running is deterministic: the ICC
profile timestamp is fixed and the geometry is drawn at 4x supersampling.

Palette provenance: the original design palette below went through two
saturation passes because the first render read as too gray. The passes
are kept explicit so the next adjustment starts from recorded values:
  pass 1 (2026-11-29): S' = S * 1.20 + 0.035
  pass 2 (2026-11-30): S' = S * 1.25 + 0.040
  pass 3 (2026-12-01): the background read too bright next to the launcher,
                       then too dark and too gray; it is set to a medium blue
                       (#4A7391)
"""

from __future__ import annotations

import colorsys
from io import BytesIO
from pathlib import Path

from PIL import Image, ImageChops, ImageCms, ImageDraw

CANVAS = 1024
SS = 4
SAFE_MARGIN = 0.12 * CANVAS

# The design palette before any saturation adjustment.
ORIGINAL = {
    "bg": "#D5DEE0",
    "body": "#3E4D56",
    "belly": "#F1EADF",
    "accent": "#B78B68",
    "window": "#E6E0D3",
}
SATURATION_PASSES = ((1.20, 0.035), (1.25, 0.040))
BACKGROUND_COLOR = "#4A7391"


def saturate(colors: dict, factor: float, lift: float) -> dict:
    out = {}
    for key, value in colors.items():
        r, g, b = hex_to_rgb(value)
        h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
        s = min(1.0, s * factor + lift)
        r, g, b = colorsys.hsv_to_rgb(h, s, v)
        out[key] = "#%02X%02X%02X" % (round(r * 255), round(g * 255), round(b * 255))
    return out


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


PALETTE = ORIGINAL
for _factor, _lift in SATURATION_PASSES:
    PALETTE = saturate(PALETTE, _factor, _lift)
PALETTE["bg"] = BACKGROUND_COLOR


def canvas(bg: str) -> Image.Image:
    return Image.new("RGB", (CANVAS * SS, CANVAS * SS), hex_to_rgb(bg))


def rr(draw: ImageDraw.ImageDraw, box: tuple[int, int, int, int], radius: int, fill: str) -> None:
    x0, y0, x1, y1 = box
    draw.rounded_rectangle(
        (x0 * SS, y0 * SS, x1 * SS, y1 * SS),
        radius=radius * SS,
        fill=hex_to_rgb(fill),
    )


def oval(draw: ImageDraw.ImageDraw, box: tuple[int, int, int, int], fill: str) -> None:
    x0, y0, x1, y1 = box
    draw.ellipse((x0 * SS, y0 * SS, x1 * SS, y1 * SS), fill=hex_to_rgb(fill))


def poly(draw: ImageDraw.ImageDraw, points: list[tuple[float, float]], fill: str) -> None:
    draw.polygon([(x * SS, y * SS) for x, y in points], fill=hex_to_rgb(fill))


def assert_safe(box: tuple[int, int, int, int], label: str) -> None:
    x0, y0, x1, y1 = box
    assert x0 >= SAFE_MARGIN, f"{label}: left margin too small"
    assert y0 >= SAFE_MARGIN, f"{label}: top margin too small"
    assert x1 <= CANVAS - SAFE_MARGIN, f"{label}: right margin too small"
    assert y1 <= CANVAS - SAFE_MARGIN, f"{label}: bottom margin too small"


def draw_tux_head(
    draw: ImageDraw.ImageDraw,
    cx: float,
    top: float,
    diameter: float,
    body: str,
    belly: str,
    accent: str,
) -> tuple[int, int, int, int]:
    """A larger Tux head for peeking compositions."""
    d = diameter
    oval(draw, (round(cx - d / 2), round(top), round(cx + d / 2), round(top + d)), body)

    patch_w = 0.28 * d
    patch_h = 0.42 * d
    patch_top = top + 0.14 * d
    for offset in (-0.15 * d, 0.15 * d):
        oval(
            draw,
            (
                round(cx + offset - patch_w / 2),
                round(patch_top),
                round(cx + offset + patch_w / 2),
                round(patch_top + patch_h),
            ),
            belly,
        )
    pupil_d = 0.085 * d
    pupil_cy = patch_top + patch_h * 0.56
    for offset in (-0.15 * d, 0.15 * d):
        oval(
            draw,
            (
                round(cx + offset - pupil_d / 2),
                round(pupil_cy - pupil_d / 2),
                round(cx + offset + pupil_d / 2),
                round(pupil_cy + pupil_d / 2),
            ),
            body,
        )

    beak_w = 0.36 * d
    beak_top = top + 0.47 * d
    beak_mid = beak_top + 0.06 * d
    beak_bottom = beak_top + 0.17 * d
    poly(
        draw,
        [
            (cx, beak_top),
            (cx + beak_w / 2, beak_mid),
            (cx, beak_bottom),
            (cx - beak_w / 2, beak_mid),
        ],
        accent,
    )
    return (round(cx - d / 2), round(top), round(cx + d / 2), round(top + d))


def draw_icon() -> Image.Image:
    img = canvas(PALETTE["bg"])
    draw = ImageDraw.Draw(img)
    head = draw_tux_head(
        draw, cx=512, top=160, diameter=430,
        body=PALETTE["body"], belly=PALETTE["belly"], accent=PALETTE["accent"])
    assert_safe(head, "tux head")
    window = (232, 448, 792, 810)
    assert_safe(window, "window")
    rr(draw, window, 80, PALETTE["window"])
    return img.resize((CANVAS, CANVAS), Image.Resampling.LANCZOS)


def save_png(image: Image.Image, path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(path, format="PNG", compress_level=9, icc_profile=SRGB)


def validate_icon(path: Path, bg: str) -> tuple[tuple[int, int, int, int], str]:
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

        bg_rgb = hex_to_rgb(bg)
        assert im.getpixel((0, 0)) == bg_rgb, f"{path.name}: corner is not the background color"
        assert im.getpixel((CANVAS - 1, CANVAS - 1)) == bg_rgb, f"{path.name}: corner is not the background color"

        bg_img = Image.new("RGB", im.size, bg_rgb)
        bbox = ImageChops.difference(im, bg_img).getbbox()
        assert bbox is not None, f"{path.name}: icon has no artwork"
        return bbox, description


def main() -> None:
    root = Path(__file__).resolve().parents[2]
    for key, value in PALETTE.items():
        print(f"{key:7s} {value}")
    final = draw_icon()
    out = root / "AppScope/resources/base/media/ulix_icon.png"
    save_png(final, out)
    bbox, description = validate_icon(out, PALETTE["bg"])
    print(f"wrote {out} bbox={bbox} icc={description}")
    preview_dir = root / "build/icon"
    for size in (96, 48):
        save_png(final.resize((size, size), Image.Resampling.LANCZOS),
                 preview_dir / f"ulix-icon-{size}.png")
    print(f"previews in {preview_dir}")


if __name__ == "__main__":
    main()
