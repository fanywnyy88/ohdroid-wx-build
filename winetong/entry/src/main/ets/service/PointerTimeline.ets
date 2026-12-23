// Pure click timing for the two pointer devices. Gesture recognition decides
// what was clicked; this module decides when each button edge happens. It owns
// no timers and no session state: tests transpile this exact source and assert
// the returned timeline.
//
// Mouse-device timelines carry no coordinates. The relative pointer is
// wherever the guest left it, and both clicks of a double-click pair are
// emitted after the second tap, so they land on the same point by
// construction. Direct-touch timelines carry the absolute point because the
// touch device must place the pointer before it presses.
//
// The guest can process several input reports in one batch. Two presses that
// reach it inside one batch share an X timestamp and Wine does not count them
// as a double click, so the two halves are separated explicitly. Direct touch
// naturally leaves ~200 ms between taps; the planned gap reproduces that for
// the queued touchpad path.
export const POINTER_CLICK_HOLD_MS: number = 120;
export const POINTER_TAP_CONFIRM_MS: number = 400;
export const POINTER_DOUBLE_CLICK_GAP_MS: number = 100;

// One button edge at an absolute host-clock time. Mouse edges leave x/y zero;
// touch edges carry the guest coordinate to anchor the absolute pointer
// before the button report.
export interface PointerAction {
  at: number;
  down: boolean;
  button: number;
  x: number;
  y: number;
}

function mouseEdge(at: number, down: boolean, button: number): PointerAction {
  return { at: at, down: down, button: button, x: 0, y: 0 };
}

function mouseClickAt(at: number, button: number): PointerAction[] {
  return [
    mouseEdge(at, true, button),
    mouseEdge(at + POINTER_CLICK_HOLD_MS, false, button)
  ];
}

// One mouse click: press now, release after the minimum poll-visible hold.
export function singleClick(at: number, button: number): PointerAction[] {
  return mouseClickAt(at, button);
}

// A first left tap held until the double-tap arm window closes. If no second
// tap arrives, this click is already scheduled; if one does, the caller
// cancels the group before it fires.
export function pendingSingleClick(tapAt: number): PointerAction[] {
  return mouseClickAt(tapAt + POINTER_TAP_CONFIRM_MS, 0);
}

// The complete double click when the first click has not been sent: both
// presses happen at the second tap's lift, at the current pointer.
export function doubleClickPair(at: number): PointerAction[] {
  const firstRelease = at + POINTER_CLICK_HOLD_MS;
  const secondPress = firstRelease + POINTER_DOUBLE_CLICK_GAP_MS;
  return [
    mouseEdge(at, true, 0),
    mouseEdge(firstRelease, false, 0),
    mouseEdge(secondPress, true, 0),
    mouseEdge(secondPress + POINTER_CLICK_HOLD_MS, false, 0)
  ];
}

// The closing click when the first click is already scheduled or has fired.
// Start it after the first release plus the inter-click gap, but never before
// the second tap has actually lifted.
export function secondClickActions(secondTapAt: number, firstReleaseAt: number): PointerAction[] {
  const at = Math.max(secondTapAt, firstReleaseAt + POINTER_DOUBLE_CLICK_GAP_MS);
  return singleClick(at, 0);
}

// Direct touch: place the absolute pointer at the finger, then press.
export function touchClick(at: number, x: number, y: number, button: number): PointerAction[] {
  return [
    { at: at, down: true, button: button, x: x, y: y },
    { at: at + POINTER_CLICK_HOLD_MS, down: false, button: button, x: x, y: y }
  ];
}
