// Rounded-screen geometry. The physical display clips its four corners; a
// desktop rectangle that spans the full screen loses the corner areas. The
// rectangle that stays inside the visible area keeps the full height and
// narrows horizontally by the corner arcs, then centers itself between the
// left and right insets.
//
// The inset math follows winetong's service/DesktopGeometry.ets so both
// products place their desktop on the same safe rectangle.
export interface ScreenCorner {
  // CornerType: top-left=0, top-right=1, bottom-right=2, bottom-left=3.
  type: number;
  // Center of the corner arc along the horizontal axis, px.
  x: number;
  // Arc radius, px.
  radius: number;
}

export interface HorizontalInsets {
  left: number;
  right: number;
}

export interface DesktopExtent {
  width: number;
  height: number;
  leftInset: number;
  rightInset: number;
}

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

// Full-height, corner-safe desktop inside a display of width x height. The
// width shrinks by both insets; callers shift the surface by
// (leftInset - rightInset) / 2 to center it in the safe rectangle.
export function cornerSafeExtent(width: number, height: number, corners: ScreenCorner[],
  margin: number = 0): DesktopExtent {
  const insets = horizontalCornerInsets(corners, width, margin);
  if (insets.left <= 0 && insets.right <= 0) {
    return { width, height, leftInset: 0, rightInset: 0 };
  }
  return {
    width: Math.max(1, width - insets.left - insets.right),
    height,
    leftInset: insets.left,
    rightInset: insets.right
  };
}
