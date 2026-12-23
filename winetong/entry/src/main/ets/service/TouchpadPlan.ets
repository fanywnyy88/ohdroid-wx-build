// Pure gesture-to-input planning for the desktop touch modes (Task M2-4).
// The two modes target different guest devices. Touchpad mode translates the
// finger into the relative mouse device: movement becomes REL deltas, taps and
// drags become button edges at the guest's current pointer. Direct touch uses
// the absolute pointer device and names a guest pixel. Gestures: one-finger
// movement = pointer movement, tap = left click, long-press = right click,
// double-tap-and-hold then move = drag, a still two-finger lift = right click,
// two-finger drag = wheel steps. The module imports nothing on purpose:
// tests/touchpad-plan-test.mjs transpiles this exact source on the build host
// and asserts on it, so the shipped rules and the checked rules cannot drift.
// Everything with component or session dependencies stays in
// components/DesktopView.ets.

// Product-wide drag multiplier from panel distance (vp) to guest pixels,
// folded into hostToGuestPointerScale by the desktop view. The host gain is
// applied before the guest pointer stack, so every speed option is half again
// as fast as the raw geometric mapping. The guest's libinput may add its own
// pointer acceleration on top for the REL device; the device check tunes this
// factor against the real feel.
export const TOUCHPAD_SENSITIVITY: number = 1.5;
// The slider's neutral option. It multiplies TOUCHPAD_SENSITIVITY above, so
// 1.0 here means 1.5x the geometric mapping on the panel.
export const DEFAULT_TOUCHPAD_SPEED: number = 1.0;
export const TOUCHPAD_MIN_SPEED: number = 0.5;
export const TOUCHPAD_MAX_SPEED: number = 2.0;

export function normalizeTouchpadSpeed(speed: number): number {
  return Number.isFinite(speed) ? Math.max(TOUCHPAD_MIN_SPEED, Math.min(TOUCHPAD_MAX_SPEED, speed)) :
    DEFAULT_TOUCHPAD_SPEED;
}

// Guest pixels per host vp for a touchpad drag: the geometric host mapping
// times the product sensitivity and the user's speed option. Keeping the
// fold here lets the host test assert the effective scale for every option.
export function touchpadPointerScale(speed: number, hostScale: number): number {
  return normalizeTouchpadSpeed(speed) * TOUCHPAD_SENSITIVITY * hostScale;
}

// Guest pixels per host vp. The host surface shows the fixed guest desktop
// fitted into its vp box; a drag across the visible surface must move the
// guest cursor across the guest desktop, so the host delta is multiplied by
// guestWidthPx / surfaceWidthVp. A missing measurement keeps the 1:1 fallback
// instead of freezing the pointer. Pure.
export function hostToGuestPointerScale(guestWidthPx: number, surfaceWidthVp: number): number {
  return Number.isFinite(guestWidthPx) && Number.isFinite(surfaceWidthVp) &&
    guestWidthPx > 0 && surfaceWidthVp > 0 ? guestWidthPx / surfaceWidthVp : 1;
}

// Hold duration (ms) at which a stationary finger lift clicks the right
// button instead of the left one. WineHua's LONG_PRESS_MS value.
export const TOUCHPAD_LONG_PRESS_MS: number = 500;

// Window (ms) after a tap in which the next Down arms the double-tap drag.
// The next Down must also stay near the previous tap's finger position (see
// TOUCHPAD_DOUBLE_TAP_ARM_DIST_PX).
export const TOUCHPAD_DOUBLE_TAP_MS: number = 400;

// Manhattan distance (guest px) between the previous tap and the next Down
// that still counts as one double-tap sequence; the arm gets twice the
// allowance so a second finger that starts a drag can drift a little. The
// touchpad compares finger positions in vp, so the view converts these limits
// with the current pointer scale before calling planPadTapNear. Without the
// check, a second tap on another target inside the time window would continue
// the previous sequence.
export const TOUCHPAD_DOUBLE_TAP_DIST_PX: number = 30;
export const TOUCHPAD_DOUBLE_TAP_ARM_DIST_PX: number = 60;

// Window (ms) after a tap in which a second tap still counts as a double
// click. The second click is then sent immediately instead of waiting for
// the next tap; otherwise two delayed taps land too far apart for Wine to
// pair them.
export const TOUCHPAD_DOUBLE_CLICK_MS: number = 500;

// Manhattan distance (vp) a finger may travel from its Down point and still
// count as a tap; further travel makes the gesture a pure pointer drag.
// The pad's fitted desktop runs at 2.5 physical px per vp (2800 px into
// 1120 vp), so this is 20 px, about the 1-2 mm a finger's centroid travels
// during a deliberate tap. The earlier 4 vp (10 px) rejected ordinary finger
// taps as drags: a tap whose finger drifted 12 px sent no click at all, while
// a motionless one did (device check on the Red Alert 2 exit dialog,
// 2026-11-28).
export const TOUCHPAD_TAP_SLOP_VP: number = 8;

// Manhattan distance (vp) after the second Down before the drag's left
// button goes down. A double click also drifts a little; this threshold sits
// above the tap slop so that drift stays a double click, while a deliberate
// drag still starts promptly.
export const TOUCHPAD_DRAG_START_VP: number = 16;

// Two-finger drag distance (vp) per injected wheel detent. ~40 physical px
// at the ~3.3 px/vp pad density, matching WineHua's SCROLL_STEP_PX.
export const TOUCHPAD_SCROLL_STEP_VP: number = 12;

// Scroll residual (vp) below which a two-finger lift counts as a right
// click instead of a scroll gesture; once a wheel detent fired, the lift
// never clicks (the judgment input is the un-emitted scroll remainder, the
// same value WineHua's lift check reads). ~20 physical px at the ~3.3 px/vp
// pad density, WineHua's TWO_FINGER_TAP_PX.
export const TOUCHPAD_TWO_FINGER_TAP_VP: number = 6;

// Direct-touch finger position (XComponent-local vp) as a guest pixel. The
// XComponent is sized to the fitted guest desktop, so its local box spans the
// whole guest extent. Pure.
export interface GuestPointPlan {
  x: number;
  y: number;
}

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

// Plan for one two-finger scroll step. stepsX/stepsY are the signed detent
// counts to inject now (InputAction.Wheel's two arguments; evdev folds them
// into REL_HWHEEL/REL_WHEEL and the guest expands each count into per-detent
// events); accX/accY keep the sub-detent remainders. The sign convention is
// content-follows-fingers: fingers up or left (negative drag deltas) yield
// negative steps, and negative REL_WHEEL/REL_HWHEEL values scroll the guest
// down/left. Both axes use the same step length, WineHua's SCROLL_STEP_PX.
export interface PadScrollPlan {
  stepsX: number;
  stepsY: number;
  accX: number;
  accY: number;
}

// Accumulates one two-finger drag delta into both scroll remainders and
// returns the signed detent counts. Pure.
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

// Resolves a single-finger lift into the button to click: 1 after a
// stationary long hold (right), 0 after a short tap (left), -1 for a drag
// (movement only, nothing to click). The values are the InputAction.Button
// first-argument indices, which the session maps to {BTN_LEFT, BTN_RIGHT,
// BTN_MIDDLE} — 0 left / 1 right / 2 middle, never the mouse's 1-based
// button numbering. Pure.
export function planPadTap(elapsedMs: number, movedVp: number): number {
  if (movedVp >= TOUCHPAD_TAP_SLOP_VP) {
    return -1;
  }
  return elapsedMs >= TOUCHPAD_LONG_PRESS_MS ? 1 : 0;
}

// True when a Down within the double-tap window of the previous tap arms the
// drag gesture. The left button is not pressed at Down: the touch handler
// presses it only after the same finger travels past TOUCHPAD_TAP_SLOP_VP,
// so a touch that merely moves the pointer never drags. lastTapMs is 0 when
// no tap is pending (a drag, scroll or long press cleared it). Pure.
export function planPadDragArm(lastTapMs: number, nowMs: number): boolean {
  return lastTapMs > 0 && nowMs - lastTapMs < TOUCHPAD_DOUBLE_TAP_MS;
}

// True when two points in the same unit are close enough to belong to one tap
// sequence. Manhattan distance; the touchpad passes finger coordinates in vp
// and a limit converted from the guest-pixel constants above. Pure.
export function planPadTapNear(x: number, y: number, tapX: number, tapY: number,
  limit: number): boolean {
  return Math.abs(x - tapX) + Math.abs(y - tapY) < limit;
}

// Resolves a two-finger lift into the button to click: 1 for a still lift
// (right click), -1 once a detent fired or the un-emitted scroll residual
// travelled past the tap threshold. Same index convention as planPadTap.
// Pure.
export function planPadTwoFingerTap(scrollResidualVp: number,
  scrollFired: boolean): number {
  if (scrollFired || scrollResidualVp >= TOUCHPAD_TWO_FINGER_TAP_VP) {
    return -1;
  }
  return 1;
}
