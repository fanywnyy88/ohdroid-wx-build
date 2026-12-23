// SPDX-License-Identifier: GPL-2.0-or-later
import { display, window } from '@kit.ArkUI';

export class ScreenInsets {
  top: number = 0;
  right: number = 0;
  bottom: number = 0;
  left: number = 0;
}

export interface PhoneScreenArea {
  fallback: ScreenInsets;
  body: string;
  boot: string;
}

export function phoneCutoutInsets(main: window.Window): ScreenInsets {
  const area = main.getWindowAvoidArea(window.AvoidAreaType.TYPE_CUTOUT);
  const rect = main.getWindowProperties().windowRect;
  const insets = new ScreenInsets();
  if (area.topRect.height > 0) insets.top = Math.max(0, area.topRect.top + area.topRect.height);
  if (area.rightRect.width > 0) insets.right = Math.max(0, rect.width - area.rightRect.left);
  if (area.bottomRect.height > 0) insets.bottom = Math.max(0, rect.height - area.bottomRect.top);
  if (area.leftRect.width > 0) insets.left = Math.max(0, area.leftRect.left + area.leftRect.width);
  return insets;
}

export async function readPhoneScreenArea(main: window.Window, fallback: ScreenInsets): Promise<PhoneScreenArea> {
  const screen = display.getDefaultDisplaySync();
  const rect = main.getWindowProperties().windowRect;
  // The guest uses the surface as its physical mode. KernariumEdges v1 takes
  // top housing geometry in an upright portrait mode. Use the window's
  // avoidance insets when the window cannot represent that geometry.
  if (screen.rotation !== 0 || screen.width >= screen.height || rect.left !== 0 || rect.top !== 0 ||
    rect.width !== screen.width || rect.height !== screen.height) {
    return { fallback: fallback, body: 'off', boot: '' };
  }

  const cutouts = (await screen.getCutoutInfo()).boundingRects;
  for (const cutout of cutouts) {
    fallback.top = Math.max(fallback.top, cutout.top + cutout.height);
  }
  if (cutouts.length !== 1) return { fallback: fallback, body: 'off', boot: '' };
  const cutout = cutouts[0];
  if (cutout.left < 0 || cutout.top < 0 || cutout.height <= 0 || cutout.width < cutout.height ||
    cutout.left + cutout.width > screen.width || (cutout.top + cutout.height) * 4 > screen.height) {
    return { fallback: fallback, body: 'off', boot: '' };
  }
  const top = `${cutout.left},${cutout.top},${cutout.width},${cutout.height}`;
  return {
    fallback: fallback,
    body: `top=l:${top} bottom=- rt=0 rb=0 pad=0`,
    // Kernarium's edges boot option uses the launch mode's physical pixels.
    boot: `1/${screen.width}x${screen.height}/l:${top}/-/0/0/0`,
  };
}
