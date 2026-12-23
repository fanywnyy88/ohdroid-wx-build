export interface DesktopSize {
  width: number;
  height: number;
}

// Corner data from display.Display.getRoundedCorner(). type uses the
// CornerType values: TOP_LEFT=0, TOP_RIGHT=1, BOTTOM_RIGHT=2, BOTTOM_LEFT=3.
// position is the corner circle center and radius its radius, both in px.
export interface ScreenCorner {
  type: number;
  x: number;
  radius: number;
}

export interface HorizontalInsets {
  left: number;
  right: number;
}

// Match the worker's ScanoutMaxDimension while preserving the desktop aspect.
const MAX_DESKTOP_AXIS: number = 4096;

export function landscapeDesktopSize(width: number, height: number,
  highResolution: boolean = true): DesktopSize {
  if (!highResolution) {
    // Render the whole desktop at half resolution and let the host upscale
    // it. Every Windows program then sees a 96 DPI surface; bitmap scaling
    // is uniform instead of per-application DPI virtualization. The default
    // true preserves the full-resolution contract for other callers.
    const full = landscapeDesktopSize(width, height);
    return { width: Math.max(1, Math.round(full.width / 2)),
      height: Math.max(1, Math.round(full.height / 2)) };
  }
  if (!Number.isFinite(width) || !Number.isFinite(height) || width < 2 || height < 2) {
    return { width: 640, height: 480 };
  }
  const longSide = Math.round(Math.max(width, height));
  const shortSide = Math.round(Math.min(width, height));
  const landscapeHeight = shortSide === longSide ? longSide * 3 / 4 : shortSide;
  const scale = Math.min(1, MAX_DESKTOP_AXIS / longSide);
  const desktopWidth = Math.round(longSide * scale);
  const desktopHeight = Math.max(1, Math.min(desktopWidth - 1, Math.round(landscapeHeight * scale)));
  return { width: desktopWidth, height: desktopHeight };
}

// The rounded screen clips the four corners. Insetting the left and right
// edges by the corner radius keeps the full height: each corner arc meets the
// left or right edge at the top and bottom, so the narrowed rectangle stays
// inside the visible area. The margin absorbs antialiasing at the tangent
// points. displayWidth, x and radius are all px.
export function horizontalCornerInsets(corners: ScreenCorner[], displayWidth: number,
  margin: number = 0): HorizontalInsets {
  let left = 0;
  let right = 0;
  for (const corner of corners) {
    if (corner.type === 0 || corner.type === 3) {
      left = Math.max(left, Math.max(corner.x, corner.radius) + margin);
    } else if (corner.type === 1 || corner.type === 2) {
      right = Math.max(right, Math.max(displayWidth - corner.x, corner.radius) + margin);
    }
  }
  return { left, right };
}

export function fitDesktopSize(viewport: DesktopSize, aspect: number): DesktopSize {
  return {
    width: Math.min(viewport.width, viewport.height * aspect),
    height: Math.min(viewport.height, viewport.width / aspect)
  };
}
