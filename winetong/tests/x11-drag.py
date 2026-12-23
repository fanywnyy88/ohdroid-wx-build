#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Measure a horizontal title-bar drag in a dedicated 640x480 WineTong test display."""
import argparse
import time

from PIL import Image, ImageChops
from Xlib import X, display
from Xlib.ext import xtest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--duration', type=float, default=1.0, help='seconds to move right by 205 px')
    args = parser.parse_args()
    if args.duration <= 0:
        parser.error('duration must be positive')

    conn = display.Display()
    root = conn.screen().root
    desktop = next(w for w in root.query_tree().children
                   if (w.get_wm_name() or '').lower() == 'winetong - wine desktop')
    probes = [w for w in desktop.query_tree().children
              if w.get_wm_name() == 'WineTong PE32+ desktop probe']
    if len(probes) != 2 or conn.screen().root_depth != 24:
        parser.error('expected two PE32+ desktop probes on a 24-bit WineTong display')
    rear, front = probes  # XQueryTree returns children in bottom-to-top stacking order.
    geometry = rear.get_geometry()
    origin = root.translate_coords(desktop, 0, 0)
    if (origin.x, origin.y, geometry.x, geometry.y, geometry.width, geometry.height) != (0, 0, 0, 0, 385, 160):
        parser.error('expected the 385x160 rear probe at the screen origin')
    image_format = next(f for f in conn.display.info.pixmap_formats if f.depth == 24)
    if conn.display.info.image_byte_order != X.LSBFirst or image_format.bits_per_pixel != 32:
        parser.error('expected little-endian 32-bit X image storage')
    front.change_attributes(event_mask=X.StructureNotifyMask)
    conn.sync()

    def image(x=6, width=184):
        data = root.get_image(x, 34, width, 120, X.ZPixmap, 0xffffffff).data
        return Image.frombytes('RGB', (width, 120), data, 'raw', 'BGRX')

    def near_black(picture):
        return sum(n for n, rgb in picture.getcolors(picture.width * picture.height) if max(rgb) < 16)

    def move(x, y):
        xtest.fake_input(conn, X.MotionNotify, root=root, x=x, y=y)
        conn.flush()

    def drag(target, duration, observe=False):
        start = front.get_geometry()
        if start.y != 0 or start.x + 120 >= conn.screen().width_in_pixels:
            raise RuntimeError('front probe title bar outside the expected drag path')
        move(start.x + 120, 12)
        time.sleep(.12)
        while conn.pending_events():
            conn.next_event()
        xtest.fake_input(conn, X.ButtonPress, 1)
        conn.sync()
        time.sleep(.08)
        positions = [start.x]
        peak = samples = 0
        first = time.monotonic()
        step = 0
        try:
            while time.monotonic() < first + duration + .35:
                elapsed = time.monotonic() - first
                next_step = min(32, int(elapsed * 32 / duration))
                if next_step > step:
                    step = next_step
                    move(start.x + 120 + round((target - start.x) * step / 32), 12)
                while conn.pending_events():
                    event = conn.next_event()
                    if event.type == X.ConfigureNotify and event.window == front:
                        positions.append(event.x)
                if observe:
                    peak = max(peak, near_black(image()))
                    samples += 1
                time.sleep(.002)
        finally:
            xtest.fake_input(conn, X.ButtonRelease, 1)
            conn.sync()
        time.sleep(.25)
        positions.append(front.get_geometry().x)
        return positions, peak, samples

    # Acquire the intact reference and restore the overlap before measuring.
    for target in (215, 0):
        pos, _, _ = drag(target, 1.5)
        if abs(pos[-1] - target) > 3:
            raise RuntimeError(f'could not position front probe at {target}, got {pos[-1]}')
        if target == 215:
            move(30, 50)
            time.sleep(.25)
            reference = image()
            if reference.getextrema()[0][1] < 240:
                raise RuntimeError('rear probe reference has no bright background')

    # Each visible pixel belongs to one of these two intact window regions.
    upper_bound = near_black(reference) + near_black(image(0, 190))
    positions, peak, samples = drag(205, args.duration, observe=True)
    if positions[-1] < 190 or len(positions) < 4:
        raise RuntimeError(f'incomplete movement, geometry events {positions}')
    time.sleep(.5)
    difference = ImageChops.difference(reference, image())
    changed = sum(n for n, color in difference.getcolors(184 * 120) if color != (0, 0, 0))
    backstep = max(0, max(a - b for a, b in zip(positions, positions[1:])))
    print(f'x={positions} max_backstep={backstep} peak_near_black={peak} '
          f'normal_upper_bound={upper_bound} samples={samples} final_changed={changed}/22080')
    return int(backstep > 0 or abs(positions[-1] - 205) > 2 or peak > upper_bound or changed > 0)


if __name__ == '__main__':
    raise SystemExit(main())
