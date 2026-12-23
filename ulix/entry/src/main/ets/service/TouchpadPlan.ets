// Touch and touchpad gesture planning for the Ulix desktop.
// The rules follow WineTong's TouchpadPlan.ets (which in turn follows
// WineHua): the guest has an absolute pointer device, so direct touch names
// a guest pixel at the finger and the touchpad moves a host-tracked cursor.
// This module has no imports; the page owns the gesture state.
export const TOUCHPAD_SENSITIVITY: number = 1.5;
export const DEFAULT_TOUCHPAD_SPEED: number = 1.0;
export const TOUCHPAD_MIN_SPEED: number = 0.5;
export const TOUCHPAD_MAX_SPEED: number = 2.0;
export const TOUCHPAD_LONG_PRESS_MS: number = 500;
export const TOUCHPAD_DOUBLE_TAP_MS: number = 400;
export const TOUCHPAD_TAP_SLOP_VP: number = 8;
export const TOUCHPAD_SCROLL_STEP_VP: number = 12;
export const TOUCHPAD_TWO_FINGER_TAP_VP: number = 6;

export function normalizeTouchpadSpeed(speed: number): number {
  return Number.isFinite(speed) ? Math.max(TOUCHPAD_MIN_SPEED, Math.min(TOUCHPAD_MAX_SPEED, speed)) :
    DEFAULT_TOUCHPAD_SPEED;
}

/** Guest pixels per host vp for a touchpad drag. */
export function touchpadPointerScale(speed: number, hostScale: number): number {
  return normalizeTouchpadSpeed(speed) * TOUCHPAD_SENSITIVITY * hostScale;
}

/** Guest pixels per host vp: the fitted desktop width over the surface vp. */
export function hostToGuestPointerScale(guestWidthPx: number, surfaceWidthVp: number): number {
  return Number.isFinite(guestWidthPx) && Number.isFinite(surfaceWidthVp) &&
    guestWidthPx > 0 && surfaceWidthVp > 0 ? guestWidthPx / surfaceWidthVp : 1;
}

export interface PadCursorPlan {
  x: number;
  y: number;
}

/** Absolute guest cursor after one touchpad move; x/y stay fractional. */
export function planPadCursor(x: number, y: number, dxVp: number, dyVp: number,
  scale: number, guestWidthPx: number, guestHeightPx: number): PadCursorPlan {
  const axis = (value: number, delta: number, limit: number): number => {
    const max = Math.max(0, limit - 1);
    return Math.min(max, Math.max(0, value + delta * scale));
  };
  return { x: axis(x, dxVp, guestWidthPx), y: axis(y, dyVp, guestHeightPx) };
}

export interface GuestPointPlan {
  x: number;
  y: number;
}

/** Direct-touch finger position (XComponent-local vp) as a guest pixel. */
export function mapTouchToGuest(touchXVp: number, touchYVp: number,
  surfaceWidthVp: number, surfaceHeightVp: number,
  guestWidthPx: number, guestHeightPx: number): GuestPointPlan {
  if (!(surfaceWidthVp > 0) || !(surfaceHeightVp > 0) ||
    !(guestWidthPx > 0) || !(guestHeightPx > 0)) {
    return { x: 0, y: 0 };
  }
  const x = Math.round(touchXVp * guestWidthPx / surfaceWidthVp);
  const y = Math.round(touchYVp * guestHeightPx / surfaceHeightVp);
  return {
    x: Math.min(guestWidthPx - 1, Math.max(0, x)),
    y: Math.min(guestHeightPx - 1, Math.max(0, y))
  };
}

export interface PadScrollPlan {
  stepsX: number;
  stepsY: number;
  accX: number;
  accY: number;
}

/** Accumulates a two-finger drag into signed wheel detents. */
export function planPadScroll(accVpX: number, accVpY: number, dxVp: number,
  dyVp: number): PadScrollPlan {
  const axis = (acc: number, delta: number): number[] => {
    const total = acc + delta;
    const steps = Math.trunc(total / TOUCHPAD_SCROLL_STEP_VP);
    return [steps, total - steps * TOUCHPAD_SCROLL_STEP_VP];
  };
  const x = axis(accVpX, dxVp);
  const y = axis(accVpY, dyVp);
  return { stepsX: x[0], stepsY: y[0], accX: x[1], accY: y[1] };
}

/** 0 left click, 1 right click after a long hold, -1 drag. */
export function planPadTap(elapsedMs: number, movedVp: number): number {
  if (movedVp >= TOUCHPAD_TAP_SLOP_VP) {
    return -1;
  }
  return elapsedMs >= TOUCHPAD_LONG_PRESS_MS ? 1 : 0;
}

/** True when a Down within the double-tap window arms the drag gesture. */
export function planPadDragArm(lastTapMs: number, nowMs: number): boolean {
  return lastTapMs > 0 && nowMs - lastTapMs < TOUCHPAD_DOUBLE_TAP_MS;
}

/** 1 for a still two-finger lift (right click), -1 otherwise. */
export function planPadTwoFingerTap(scrollResidualVp: number,
  scrollFired: boolean): number {
  if (scrollFired || scrollResidualVp >= TOUCHPAD_TWO_FINGER_TAP_VP) {
    return -1;
  }
  return 1;
}
