// Desktop view for WineTong: the resident Wine desktop branch. The container
// mounts this component unconditionally at the bottom of its root Stack, so
// the XComponent below is never created or destroyed across launcher/desktop
// switches — a view switch only lets the launcher shell cover the surface.
// The component owns the desktop mechanics migrated from the container: the
// frame pump (one 32 ms tick: session output, ctl drain, present), the input
// injection (pointer deltas, buttons, wheel, touch, physical keys, the
// on-screen keyboard, touchpad mode) and the focus/frame restore on
// desktop (re-)entry. Session lifecycle stays in the
// container: nothing here starts or stops the session, and a view switch
// never restarts it.
import { common } from '@kit.AbilityKit';
import { display, promptAction, UIContext } from '@kit.ArkUI';
import { KeyCode, pointer } from '@kit.InputKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { GuestSurface, InputAction, SessionController, SessionPhase } from '../service/SessionController';
import { DEFAULT_TOUCHPAD_SPEED, GuestPointPlan, hostToGuestPointerScale, mapTouchToGuest, planPadDragArm, planPadScroll, planPadTap, planPadTapNear, planPadTwoFingerTap, touchpadPointerScale, TOUCHPAD_DOUBLE_CLICK_MS, TOUCHPAD_DOUBLE_TAP_ARM_DIST_PX, TOUCHPAD_DOUBLE_TAP_DIST_PX, TOUCHPAD_DRAG_START_VP, TOUCHPAD_TAP_SLOP_VP } from '../service/TouchpadPlan';
import { InputScheduler } from '../service/InputScheduler';
import { doubleClickPair, pendingSingleClick, POINTER_CLICK_HOLD_MS, PointerAction, secondClickActions, singleClick, touchClick } from '../service/PointerTimeline';
import { loadSettings, saveSettings } from '../service/SettingsStore';
import { DesktopSize, ScreenCorner, fitDesktopSize, horizontalCornerInsets } from '../service/DesktopGeometry';
import sessionNative from 'libwinetong_session.so';
import { DesktopIme } from '../service/DesktopIme';
import { DesktopToolbar } from './DesktopToolbar';

const DESKTOP_FOCUS_ID: string = 'wine-desktop';
const KEY_HEIGHT_VP: number = 38;
const KEY_PANEL_MAX_WIDTH_VP: number = 810;
// Keep the desktop rectangle a couple of pixels inside the corner arcs so
// antialiasing at the tangent point cannot clip the first/last column.
const CORNER_MARGIN_PX: number = 2;
// Minimum hold of a synthesized tap (direct touch and touchpad). DirectInput
// games sample the button state once per frame; a down+up pair sent back to
// back falls entirely between two samples and reads as "never pressed".
// Any later input flushes the held button first, so the pulse never extends
// into the next gesture.

interface GuestExtent {
  width: number;   // px
  height: number;  // px
  offsetX: number; // vp; positive shifts the surface right
}
// Fixed dark overlay palette: the guest picture does not follow the app
// theme, so the toolbar and the keyboard panel keep one dark scheme instead
// of theme-aware color resources (same reasoning as WineHua's floating bar).
const OVERLAY_PANEL_BG: string = 'rgba(0,0,0,0.35)';
const OVERLAY_KEY_BG: string = '#1A000000';
const OVERLAY_KEY_BORDER: string = '#66FFFFFF';
const OVERLAY_KEY_ACTIVE: string = '#33FFFFFF';

// One keyboard cap. code is the ArkUI KeyCode handed to the session input
// path (the session maps it to the guest's Linux key codes); mod latches the
// cap as a modifier (1 Shift / 2 Ctrl / 4 Alt) instead of sending events; a
// non-empty shiftLabel swaps the cap face while Shift is latched — the guest
// resolves the shifted symbol from the injected modifier state. small marks
// word caps, which get a smaller face than single glyphs.
interface KeyCap {
  label: ResourceStr;
  code: number;
  weight: number;
  mod: number;
  shiftLabel: ResourceStr;
  small: boolean;
}

function key(label: ResourceStr, code: number, weight: number = 1, mod: number = 0,
  shiftLabel: ResourceStr = '', small: boolean = false): KeyCap {
  return { label: label, code: code, weight: weight, mod: mod, shiftLabel: shiftLabel, small: small };
}

// ArkUI letter codes run A-Z alphabetically (KEYCODE_A..KEYCODE_Z), not
// along the QWERTY rows, so every letter cap carries its own label's code.
function letterKeys(labels: string): KeyCap[] {
  const out: KeyCap[] = [];
  for (let i = 0; i < labels.length; i++) {
    out.push(key(labels[i], KeyCode.KEYCODE_A + (labels.charCodeAt(i) - 0x41)));
  }
  return out;
}

// First-version basic key set: F row, number/symbol row, three letter rows,
// editing and arrow row. Coverage mirrors the batch-1 reference panel,
// expressed in the ArkUI KeyCodes the session injection accepts.
const KEY_ROWS: KeyCap[][] = [
  [key($r('app.string.desktop_kb_esc'), KeyCode.KEYCODE_ESCAPE, 1.3, 0, '', true),
   key('F1', KeyCode.KEYCODE_F1, 1, 0, '', true), key('F2', KeyCode.KEYCODE_F2, 1, 0, '', true),
   key('F3', KeyCode.KEYCODE_F3, 1, 0, '', true), key('F4', KeyCode.KEYCODE_F4, 1, 0, '', true),
   key('F5', KeyCode.KEYCODE_F5, 1, 0, '', true), key('F6', KeyCode.KEYCODE_F6, 1, 0, '', true),
   key('F7', KeyCode.KEYCODE_F7, 1, 0, '', true), key('F8', KeyCode.KEYCODE_F8, 1, 0, '', true),
   key('F9', KeyCode.KEYCODE_F9, 1, 0, '', true), key('F10', KeyCode.KEYCODE_F10, 1, 0, '', true),
   key('F11', KeyCode.KEYCODE_F11, 1, 0, '', true), key('F12', KeyCode.KEYCODE_F12, 1, 0, '', true),
   key($r('app.string.desktop_kb_del'), KeyCode.KEYCODE_FORWARD_DEL, 1.1, 0, '', true)],
  [key('`', KeyCode.KEYCODE_GRAVE, 0.9, 0, '~'),
   key('1', KeyCode.KEYCODE_1, 1, 0, '!'), key('2', KeyCode.KEYCODE_2, 1, 0, '@'),
   key('3', KeyCode.KEYCODE_3, 1, 0, '#'), key('4', KeyCode.KEYCODE_4, 1, 0, '$'),
   key('5', KeyCode.KEYCODE_5, 1, 0, '%'), key('6', KeyCode.KEYCODE_6, 1, 0, '^'),
   key('7', KeyCode.KEYCODE_7, 1, 0, '&'), key('8', KeyCode.KEYCODE_8, 1, 0, '*'),
   key('9', KeyCode.KEYCODE_9, 1, 0, '('), key('0', KeyCode.KEYCODE_0, 1, 0, ')'),
   key('-', KeyCode.KEYCODE_MINUS, 1, 0, '_'), key('=', KeyCode.KEYCODE_EQUALS, 1, 0, '+'),
   key('⌫', KeyCode.KEYCODE_DEL, 1.4)],
  [key($r('app.string.desktop_kb_tab'), KeyCode.KEYCODE_TAB, 1.5, 0, '', true)]
    .concat(letterKeys('QWERTYUIOP'))
    .concat([key('[', KeyCode.KEYCODE_LEFT_BRACKET, 1, 0, '{'),
      key(']', KeyCode.KEYCODE_RIGHT_BRACKET, 1, 0, '}'),
      key('\\', KeyCode.KEYCODE_BACKSLASH, 1.05, 0, '|')]),
  [key($r('app.string.desktop_kb_ctrl'), KeyCode.KEYCODE_CTRL_LEFT, 1.7, 2, '', true)]
    .concat(letterKeys('ASDFGHJKL'))
    .concat([key(';', KeyCode.KEYCODE_SEMICOLON, 1.05, 0, ':'),
      key("'", KeyCode.KEYCODE_APOSTROPHE, 1.05, 0, '"'),
      key($r('app.string.desktop_kb_enter'), KeyCode.KEYCODE_ENTER, 1.8, 0, '', true)]),
  [key($r('app.string.desktop_kb_shift'), KeyCode.KEYCODE_SHIFT_LEFT, 1.9, 1, '', true)]
    .concat(letterKeys('ZXCVBNM'))
    .concat([key(',', KeyCode.KEYCODE_COMMA, 1, 0, '<'), key('.', KeyCode.KEYCODE_PERIOD, 1, 0, '>'),
      key('/', KeyCode.KEYCODE_SLASH, 1, 0, '?'), key('↑', KeyCode.KEYCODE_DPAD_UP, 1.1),
      key($r('app.string.desktop_kb_shift'), KeyCode.KEYCODE_SHIFT_RIGHT, 1.5, 1, '', true)]),
  [key($r('app.string.desktop_kb_alt'), KeyCode.KEYCODE_ALT_LEFT, 1.5, 4, '', true),
   key($r('app.string.desktop_kb_space'), KeyCode.KEYCODE_SPACE, 3.2, 0, '', true),
   key($r('app.string.desktop_kb_home'), KeyCode.KEYCODE_MOVE_HOME, 1.1, 0, '', true),
   key($r('app.string.desktop_kb_end'), KeyCode.KEYCODE_MOVE_END, 1.1, 0, '', true),
   key($r('app.string.desktop_kb_pgup'), KeyCode.KEYCODE_PAGE_UP, 1.1, 0, '', true),
   key($r('app.string.desktop_kb_pgdn'), KeyCode.KEYCODE_PAGE_DOWN, 1.1, 0, '', true),
   key('←', KeyCode.KEYCODE_DPAD_LEFT, 1.1), key('↓', KeyCode.KEYCODE_DPAD_DOWN, 1.1),
   key('→', KeyCode.KEYCODE_DPAD_RIGHT, 1.1)]
];

// Latch bit → injected modifier KeyCode. Both Shift caps latch the same bit,
// and the injected events always use the left-hand code, so a latch can
// never strand a right-hand cap's code in the guest.
const MOD_CODES: number[][] = [
  [1, KeyCode.KEYCODE_SHIFT_LEFT], [2, KeyCode.KEYCODE_CTRL_LEFT], [4, KeyCode.KEYCODE_ALT_LEFT]
];

// keyView input. Must be passed to the @Builder as one object literal: the
// literal goes by reference, so pressed/latched updates re-render the cap —
// primitive parameters are snapshot-frozen (WineHua's floating bar lesson).
interface KeySpec {
  cap: KeyCap;
  pressed: boolean;
  latched: boolean;
  shiftActive: boolean;
}

@Component
export struct DesktopView {
  @Consume @Watch('onDesktopSwitch') desktopActive: boolean;
  @Consume session: SessionController;
  // Page edges the component cannot observe itself: the container bumps the
  // release serial when the page hides and the repaint serial when the page
  // is shown again. Serials (not booleans) so repeated edges still deliver.
  @Consume @Watch('onInputRelease') inputReleaseSerial: number;
  @Consume @Watch('onDesktopRepaint') desktopRepaintSerial: number;
  @State private viewport: DesktopSize = { width: 0, height: 0 };
  // Horizontal shift that centers the fitted surface inside the safe
  // rectangle when the left and right corner radii differ.
  @State private cornerOffsetX: number = 0;
  private rawViewport: DesktopSize = { width: 0, height: 0 };
  private readonly ime: DesktopIme = new DesktopIme(
    sessionNative.desktopImeStart, sessionNative.desktopImeStop, sessionNative.desktopImeSend,
  );
  @State private keyboardOpen: boolean = false;
  @State private touchpadEnabled: boolean = false;
  private autoShowIme: boolean = false;
  private touchpadSpeed: number = DEFAULT_TOUCHPAD_SPEED;
  @State private pressedCodes: number[] = [];
  @State private modMask: number = 0;
  private readonly surface: GuestSurface = new GuestSurface();
  private poll: number = -1;
  private pointerSet: boolean = false;
  private pointerX: number = 0;
  private pointerY: number = 0;
  // The guest draws its own cursor into the presented frame. Hide the
  // HarmonyOS pointer while it is over the desktop surface so a physical
  // mouse shows one cursor instead of two.
  private pointerOverDesktop: boolean = false;
  private pageVisible: boolean = true;
  private systemPointerHidden: boolean = false;
  private systemPointerInitialized: boolean = false;
  private desktopFocusRequested: boolean = false;
  private readonly modsAtDown: Map<number, number> = new Map();
  // Touchpad mode drives the relative mouse device. Finger movement becomes
  // REL deltas through InputAction.Motion; taps, double taps and the drag's
  // held button are button edges on the same device. The guest pointer stays
  // wherever the guest left it, so the host tracks no cursor position: the
  // last tap's finger position is enough to decide whether the next Down
  // belongs to the same tap sequence. The one held button is the double-tap
  // drag's left button, which goes down after the second finger travels past
  // the tap slop and is released on lift, cancel, two-finger scroll or any
  // release edge; ReleaseAll's held-button sweep stays as the backstop.
  private padDown: boolean = false;
  private padDownX: number = 0;
  private padDownY: number = 0;
  private padLastX: number = 0;
  private padLastY: number = 0;
  private padDownTime: number = 0;
  private padLastTapTime: number = 0;
  // Finger position (vp) of the last left tap, for the double-tap distance.
  private padTapFx: number = 0;
  private padTapFy: number = 0;
  // Mouse-device button edges (touchpad taps and drags). Gesture recognition
  // only submits timelines and cancels groups; it never owns a click timer.
  private readonly mouseClicks: InputScheduler = new InputScheduler(
    (action: PointerAction): boolean => this.executeMouseAction(action));
  // Absolute touch-device button edges (direct touch). The press anchors the
  // pointer at the finger before the button report.
  private readonly touchClicks: InputScheduler = new InputScheduler(
    (action: PointerAction): boolean => this.executeTouchAction(action));
  // The single mouse tap waiting out the double-tap window. Its click is
  // already in the scheduler; these fields let a second tap decide whether to
  // cancel it or flush it before starting a new gesture.
  private pendingTapGroup: number = -1;
  private pendingTapPressAt: number = 0;
  // The pair emitted for a completed double click or for its closing half.
  // A new gesture cancels the unexecuted edges of this group.
  private padSequenceGroup: number = -1;
  private lastSingleReleaseAt: number = 0;
  private padDragArmed: boolean = false;
  // True when this Down arrived inside the double-click window of the last
  // tap. The lift then sends the closing click, even if it landed after the
  // shorter drag-arm window.
  private padSecondTap: boolean = false;
  private padDragging: boolean = false;
  private padScrolling: boolean = false;
  private padScrollLastX: number = 0;
  private padScrollLastY: number = 0;
  private padScrollAccX: number = 0;
  private padScrollAccY: number = 0;
  private padScrollFired: boolean = false;
  // Direct touch follows WineHua's PENDING state machine on the absolute
  // pointer: Down places the guest cursor at the finger and records it without
  // pressing; movement under the tap slop leaves the cursor there; crossing
  // the slop presses the left button and follows the finger; a stationary lift
  // clicks at the Down point (left, or right after the long-press window).
  private touchPending: boolean = false;
  private touchDragging: boolean = false;
  private touchDownX: number = 0;
  private touchDownY: number = 0;
  private touchDownTime: number = 0;
  private touchScrollActive: boolean = false;
  private touchScrollLastX: number = 0;
  private touchScrollLastY: number = 0;
  private touchScrollAccX: number = 0;
  private touchScrollAccY: number = 0;
  // Mouse button whose release is held back to POINTER_CLICK_HOLD_MS, the same
  // DirectInput-poll contract the synthesized tap obeys. A physical click
  // lasts long enough on its own; an injected/normalized click (uitest, some
  // touchpad drivers) can otherwise deliver down+up inside one poll.
  private mouseButton: number = -1;
  private mouseDownTime: number = 0;
  private mouseUpTimer: number = -1;

  aboutToAppear(): void {
    const settings = loadSettings(this.hostContext());
    this.touchpadEnabled = settings.touchpadByDefault;
    this.autoShowIme = settings.autoShowIme;
    this.touchpadSpeed = settings.touchpadSpeed;
    this.poll = setInterval(() => this.tick(), 32);
  }

  private onViewportChange(width: number, height: number): void {
    if (width <= 0 || height <= 0) return;
    if (this.rawViewport.width === width && this.rawViewport.height === height) return;
    this.rawViewport = { width, height };
    const ui = this.getUIContext();
    const extent = this.guestExtent(width, height, ui);
    this.cornerOffsetX = extent.offsetX;
    hilog.info(0, 'WineTong',
      'Desktop extent hostVp=%{public}dx%{public}d guestPx=%{public}dx%{public}d offsetVp=%{public}d',
      Math.round(width), Math.round(height), Math.round(extent.width), Math.round(extent.height),
      Math.round(extent.offsetX));
    if (this.viewport.width === width && this.viewport.height === height) return;
    if (this.desktopActive) this.releaseInput();
    this.viewport = { width, height };
    this.session.noteDesktopExtent(extent.width, extent.height, this.hostContext());
  }

  // The guest desktop resolution comes from the physical display, the same
  // source WineHua uses for its desktop window. The hosting XComponent only
  // letterboxes that fixed desktop, so hiding the system bars or opening the
  // desktop full screen cannot leave letterbox bands. The horizontal corner
  // inset narrows the long side by the screen radius while the short side
  // keeps the full display extent.
  private guestExtent(hostWidth: number, hostHeight: number, ui: UIContext): GuestExtent {
    const fallback: GuestExtent = {
      width: ui.vp2px(hostWidth),
      height: ui.vp2px(hostHeight),
      offsetX: 0
    };
    try {
      const d = display.getDefaultDisplaySync();
      const longSide = Math.max(d.width, d.height);
      const shortSide = Math.min(d.width, d.height);
      let guestLong = longSide;
      let offsetX = 0;
      // The corner inset only applies when the host covers the display's
      // width; a freeform or split window keeps its own bounds. The inset
      // goes on the desktop's long side in either orientation, so a session
      // started in portrait already carries the safe width when the device
      // rotates to landscape.
      if (Math.abs(ui.vp2px(hostWidth) - d.width) <= 2) {
        try {
          const corners: ScreenCorner[] = [];
          for (const corner of d.getRoundedCorner()) {
            corners.push({ type: corner.type, x: corner.position.x, radius: corner.radius });
          }
          const insets = horizontalCornerInsets(corners, d.width, CORNER_MARGIN_PX);
          const longInset = Math.max(insets.left, insets.right);
          if (longInset > 0) {
            guestLong = Math.max(1, longSide - 2 * longInset);
            if (hostWidth > hostHeight) {
              offsetX = (ui.px2vp(insets.left) - ui.px2vp(insets.right)) / 2;
            }
          }
        } catch (_) {
          // A display without rounded-corner data keeps the full extent.
        }
      }
      const landscape = d.width >= d.height;
      return {
        width: landscape ? guestLong : shortSide,
        height: landscape ? shortSide : guestLong,
        offsetX
      };
    } catch (_) {
      return fallback;
    }
  }

  private hostContext(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  aboutToDisappear(): void {
    this.ime.close(this.getUIContext());
    clearInterval(this.poll);
    this.releaseInput();
    this.pageVisible = false;
    this.updateSystemPointer();
  }

  private onDesktopSwitch(): void {
    if (this.desktopActive) {
      // (Re-)entry: the pointer anchor is stale after any release, restart
      // the deltas from the next move.
      this.pointerSet = false;
      const settings = loadSettings(this.hostContext());
      this.autoShowIme = settings.autoShowIme;
      this.touchpadSpeed = settings.touchpadSpeed;
      if (settings.touchpadByDefault) {
        this.closeKeyboardPanel();
        this.touchpadEnabled = true;
      } else {
        this.closeTouchpadMode();
      }
    } else {
      this.ime.close(this.getUIContext());
      // Any exit from the desktop must leave no held keys or buttons in the
      // guest (the toolbar click also releases before flipping the flag;
      // this watch is the safety net for container-driven switches).
      this.releaseInput();
    }
    this.updateSystemPointer();
  }

  private onInputRelease(): void {
    this.ime.close(this.getUIContext());
    this.pageVisible = false;
    this.releaseInput();
    this.updateSystemPointer();
  }

  private onDesktopRepaint(): void {
    this.pageVisible = true;
    this.surface.repaint = true;
    this.updateSystemPointer();
  }

  // One frame tick: the controller reads session output, drains ctl replies
  // and presents frames on the always-mounted guest surface. While the
  // desktop branch is active the first tick takes focus back to the guest
  // surface, so keys and pointer deltas reach Wine after the round trip.
  private tick(): void {
    this.session.update(this.surface);
    if (this.desktopActive && this.session.phase === SessionPhase.Desktop) {
      if (!this.desktopFocusRequested) {
        this.desktopFocusRequested = true;
        // One forced full frame on (re)entry — pages and the container only
        // flip desktopActive; this tick provides the restore.
        this.surface.repaint = true;
        this.getUIContext().getFocusController().requestFocus(DESKTOP_FOCUS_ID);
      }
    } else {
      this.desktopFocusRequested = false;
    }
    this.updateIme();
    this.updateSystemPointer();
  }

  private updateIme(): void {
    const active = this.pageVisible && this.desktopActive && this.session.phase === SessionPhase.Desktop;
    this.ime.update(this.getUIContext(), active, this.autoShowIme, this.keyboardOpen);
  }

  // The guest renders the cursor in its framebuffer. The HarmonyOS pointer
  // must be hidden while it is over that surface and restored over host
  // overlays, outside the desktop, and when the page is not visible.
  private systemPointerShouldHide(): boolean {
    return this.pageVisible && this.desktopActive && this.session.phase === SessionPhase.Desktop &&
      this.pointerOverDesktop && !this.keyboardOpen;
  }

  private updateSystemPointer(): void {
    const hide = this.systemPointerShouldHide();
    if (this.systemPointerInitialized && hide === this.systemPointerHidden) return;
    try {
      pointer.setPointerVisibleSync(!hide);
      this.systemPointerHidden = hide;
      this.systemPointerInitialized = true;
      hilog.info(0, 'WineTong', 'system-pointer %{public}s over-desktop=%{public}d desktop=%{public}d',
        hide ? 'HIDE' : 'SHOW', this.pointerOverDesktop ? 1 : 0, this.desktopActive ? 1 : 0);
    } catch (err) {
      hilog.warn(0, 'WineTong', 'system-pointer failed: %{public}s', JSON.stringify(err));
    }
  }

  private input(action: InputAction, first: number, second: number): boolean {
    // A new input edge ends a synthesized click that is still held; the
    // schedulers skip their now-redundant release edges.
    this.mouseClicks.flushHeld();
    this.touchClicks.flushHeld();
    // Motion belongs to the gesture that is holding the button (a drag), so
    // only a different input ends a pending mouse release early.
    if (action !== InputAction.Motion) this.flushMouseRelease();
    return this.sendInput(action, first, second);
  }

  // Raw injection used by the schedulers; every other path goes through
  // input(), which ends a held synthesized click first so the next gesture
  // starts with the button already released.
  private sendInput(action: InputAction, first: number, second: number): boolean {
    return this.session.input(action, first, second);
  }

  // Mouse scheduler callback: the relative pointer already sits where the
  // gesture left it, so a click is only the button edge.
  private executeMouseAction(action: PointerAction): boolean {
    if (action.down) {
      hilog.debug(0, 'WineTongInput', 'mouse click button=' + action.button);
      return this.sendInput(InputAction.Button, action.button, 1);
    }
    hilog.debug(0, 'WineTongInput', 'mouse release button=' + action.button);
    return this.sendInput(InputAction.Button, action.button, 0);
  }

  // Touch scheduler callback: a press re-anchors the absolute pointer at the
  // click point before the button report; a release only lifts the button.
  private executeTouchAction(action: PointerAction): boolean {
    if (action.down) {
      if (!this.sendInput(InputAction.MotionAbs, action.x, action.y)) return false;
      if (!this.sendInput(InputAction.TouchButton, action.button, 1)) return false;
      hilog.debug(0, 'WineTongInput',
        'touch click button=' + action.button + ' at=' + action.x + ',' + action.y);
      return true;
    }
    hilog.debug(0, 'WineTongInput', 'touch release button=' + action.button);
    return this.sendInput(InputAction.TouchButton, action.button, 0);
  }

  // Schedules a single mouse click at an explicit host-clock time.
  private scheduleMouseClick(at: number, button: number): number {
    const group = this.mouseClicks.nextGroup();
    this.mouseClicks.schedule(group, singleClick(at, button));
    return group;
  }

  // Schedules one direct-touch click at a guest point.
  private scheduleTouchClick(at: number, x: number, y: number, button: number): number {
    const group = this.touchClicks.nextGroup();
    this.touchClicks.schedule(group, touchClick(at, x, y, button));
    return group;
  }

  private schedulePendingTap(now: number): void {
    this.cancelPendingTap();
    const group = this.mouseClicks.nextGroup();
    const actions = pendingSingleClick(now);
    this.mouseClicks.schedule(group, actions);
    this.pendingTapGroup = group;
    this.pendingTapPressAt = actions[0].at;
    this.lastSingleReleaseAt = actions[1].at;
  }

  // The pending first click did not become a double tap. Send it now, before
  // the new gesture starts moving the pointer, instead of letting it fire
  // later inside that gesture.
  private flushPendingTap(now: number): void {
    if (this.pendingTapGroup < 0) return;
    this.mouseClicks.cancel(this.pendingTapGroup);
    this.pendingTapGroup = -1;
    this.scheduleMouseClick(now, 0);
    this.lastSingleReleaseAt = now + POINTER_CLICK_HOLD_MS;
  }

  private cancelPendingTap(): void {
    if (this.pendingTapGroup >= 0) {
      this.mouseClicks.cancel(this.pendingTapGroup);
      this.pendingTapGroup = -1;
    }
  }

  private cancelPadSequence(): void {
    if (this.padSequenceGroup >= 0) {
      this.mouseClicks.cancel(this.padSequenceGroup);
      this.padSequenceGroup = -1;
    }
  }

  private scheduleDoubleClick(now: number): void {
    this.cancelPendingTap();
    this.cancelPadSequence();
    const group = this.mouseClicks.nextGroup();
    this.mouseClicks.schedule(group, doubleClickPair(now));
    this.padSequenceGroup = group;
  }

  private scheduleSecondClick(now: number): void {
    this.cancelPadSequence();
    const group = this.mouseClicks.nextGroup();
    this.mouseClicks.schedule(group, secondClickActions(now, this.lastSingleReleaseAt));
    this.padSequenceGroup = group;
  }

  // Mouse press/release pairs obey the same poll-visible hold as the
  // synthesized tap: DirectInput games sample the button once per frame, so
  // down+up sent in one batch reads as "never pressed". Any later input
  // flushes the held button first, so the hold never extends into the next
  // gesture.
  private mousePress(button: number): void {
    this.mouseClicks.flushHeld();
    this.touchClicks.flushHeld();
    this.flushMouseRelease();
    if (!this.sendInput(InputAction.Button, button, 1)) return;
    this.mouseButton = button;
    this.mouseDownTime = Date.now();
  }

  private mouseRelease(button: number): void {
    if (this.mouseButton !== button) {
      this.sendInput(InputAction.Button, button, 0);
      return;
    }
    const remaining = POINTER_CLICK_HOLD_MS - (Date.now() - this.mouseDownTime);
    if (remaining <= 0) {
      this.mouseButton = -1;
      this.sendInput(InputAction.Button, button, 0);
      return;
    }
    this.mouseUpTimer = setTimeout(() => {
      this.mouseUpTimer = -1;
      const held = this.mouseButton;
      this.mouseButton = -1;
      if (held >= 0) this.sendInput(InputAction.Button, held, 0);
    }, remaining);
  }

  private flushMouseRelease(): void {
    if (this.mouseUpTimer >= 0) {
      clearTimeout(this.mouseUpTimer);
      this.mouseUpTimer = -1;
    }
    if (this.mouseButton >= 0) {
      const button = this.mouseButton;
      this.mouseButton = -1;
      hilog.debug(0, 'WineTongInput', 'mouse release button=%{public}d', button);
      this.sendInput(InputAction.Button, button, 0);
    }
  }

  private releaseInput(): void {
    this.mouseClicks.cancelAll();
    this.touchClicks.cancelAll();
    this.pendingTapGroup = -1;
    this.padSequenceGroup = -1;
    this.flushMouseRelease();
    this.pointerSet = false;
    this.resetPadGesture();
    // A release edge ends the tap sequence; a stale tap time must not arm a
    // double-tap drag for the next gesture after a blur or mode switch.
    this.padLastTapTime = 0;
    this.touchPending = false;
    this.touchDragging = false;
    this.resetTouchScroll();
    // The keyboard caps' visual state must not outlive the release: a cap
    // could be mid-press when the page hides with the panel open. The latch
    // mask never reaches the guest by itself, so it can stay. Closing the
    // panel releases nothing extra; this path runs on real release edges.
    this.pressedCodes = [];
    this.modsAtDown.clear();
    this.input(InputAction.ReleaseAll, 0, 0);
  }

  private move(x: number, y: number): void {
    if (!this.pointerSet) {
      this.pointerSet = true;
      this.pointerX = x;
      this.pointerY = y;
      return;
    }
    const scale = this.pointerScale();
    const dx = Math.round((x - this.pointerX) * scale);
    const dy = Math.round((y - this.pointerY) * scale);
    if ((dx !== 0 || dy !== 0) && this.input(InputAction.Motion, dx, dy)) {
      // The anchor stays in host vp while the injected delta is guest px; a
      // failed send keeps the old anchor so the next move retries the whole
      // displacement instead of losing it.
      this.pointerX = x;
      this.pointerY = y;
    }
  }

  // Host vp to guest px. The XComponent fits the fixed guest desktop into the
  // viewport, so its fitted width is the reference: a drag across the visible
  // surface must traverse the whole guest desktop width. This is the geometric
  // mapping only; the guest's pointer stack may add its own acceleration on
  // top for relative motion.
  private pointerScale(): number {
    const surface = fitDesktopSize(this.viewport, this.session.desktopAspect);
    return hostToGuestPointerScale(this.session.guestDesktopWidth(), surface.width);
  }

  private surfaceSize(): DesktopSize {
    return fitDesktopSize(this.viewport, this.session.desktopAspect);
  }

  // Finger position in the XComponent's local box to a guest pixel. The
  // component is sized to the fitted guest desktop, so local vp span the
  // whole guest extent.
  private guestPoint(x: number, y: number): GuestPointPlan {
    const surface = this.surfaceSize();
    return mapTouchToGuest(x, y, surface.width, surface.height,
      this.session.guestDesktopWidth(), this.session.guestDesktopHeight());
  }

  private sendPointerAbs(x: number, y: number): void {
    this.input(InputAction.MotionAbs, x, y);
  }

  private sendMods(mask: number, down: number): void {
    for (const mod of MOD_CODES) {
      if ((mask & mod[0]) !== 0) {
        this.input(InputAction.Key, mod[1], down);
      }
    }
  }

  // Cap tap semantics (batch-1 reference panel): modifiers only flip the
  // latch — they are never sent alone, so a forgotten latch cannot leave a
  // stuck modifier in the guest. A normal key injects the latched modifiers
  // down, then the key down/up, then the same modifiers up.
  private onKeyTouch(cap: KeyCap, event: TouchEvent): void {
    if (cap.mod !== 0) {
      if (event.type === TouchType.Down) {
        this.modMask = this.modMask ^ cap.mod;
      }
      return;
    }
    if (event.type === TouchType.Down) {
      const mask = this.modMask;
      this.modsAtDown.set(cap.code, mask);
      this.sendMods(mask, 1);
      this.input(InputAction.Key, cap.code, 1);
      this.modMask = 0;
      this.pressedCodes = this.pressedCodes.concat([cap.code]);
    } else if (event.type === TouchType.Up || event.type === TouchType.Cancel) {
      if (this.pressedCodes.indexOf(cap.code) < 0) {
        return;
      }
      this.input(InputAction.Key, cap.code, 0);
      this.sendMods(this.modsAtDown.get(cap.code) ?? 0, 0);
      this.modsAtDown.delete(cap.code);
      this.pressedCodes = this.pressedCodes.filter((code: number) => code !== cap.code);
    }
  }

  // Relative gestures run on the desktop surface while touchpad mode is
  // enabled. The touchpad is a mouse to the guest: one-finger movement emits
  // REL deltas, tap = left click, long-press = right click, double-tap then
  // move = drag, still two-finger lift = right click, two-finger vertical drag
  // = wheel. The timing rules live in TouchpadPlan; this section only tracks
  // the gesture and the guest devices stay untouched by absolute positions.

  // Releases the double-tap drag's left button, if one is held. Every path
  // that can end a drag calls this before dropping the gesture state so the
  // guest never keeps a stranded BTN_LEFT.
  private releasePadDrag(): void {
    if (this.padDragging) {
      this.input(InputAction.Button, 0, 0);
      this.padDragging = false;
    }
  }

  // Drops the in-flight pad gesture. A held drag button is released; the
  // tap record survives because it is what arms the next gesture's drag.
  private resetPadGesture(): void {
    this.releasePadDrag();
    this.padDown = false;
    this.padDragArmed = false;
    this.padSecondTap = false;
    this.padScrolling = false;
    this.padScrollAccX = 0;
    this.padScrollAccY = 0;
    this.padScrollFired = false;
  }

  // Direct-touch two-finger scroll state: the touches' midpoint drives wheel
  // detents and a still lift does not click. Kept apart from the touchpad
  // scroll state because the touchpad adds its own two-finger right-click
  // judgment on top of the same detent plan.
  private resetTouchScroll(): void {
    this.touchScrollActive = false;
    this.touchScrollAccX = 0;
    this.touchScrollAccY = 0;
  }

  private onTouchScroll(event: TouchEvent): void {
    let midX = 0;
    let midY = 0;
    for (let i = 0; i < event.touches.length; i++) {
      midX += event.touches[i].x;
      midY += event.touches[i].y;
    }
    midX /= event.touches.length;
    midY /= event.touches.length;
    if (!this.touchScrollActive) {
      this.touchScrollActive = true;
      this.touchScrollLastX = midX;
      this.touchScrollLastY = midY;
      this.touchScrollAccX = 0;
      this.touchScrollAccY = 0;
      // Direct touch scrolls at the finger midpoint; the wheel goes to the
      // window under the pointer.
      const point = this.guestPoint(midX, midY);
      this.sendPointerAbs(point.x, point.y);
      return;
    }
    if (event.type !== TouchType.Move) {
      return;
    }
    const plan = planPadScroll(this.touchScrollAccX, this.touchScrollAccY,
      midX - this.touchScrollLastX, midY - this.touchScrollLastY);
    this.touchScrollLastX = midX;
    this.touchScrollLastY = midY;
    this.touchScrollAccX = plan.accX;
    this.touchScrollAccY = plan.accY;
    if (plan.stepsX !== 0 || plan.stepsY !== 0) {
      this.input(InputAction.Wheel, plan.stepsX, plan.stepsY);
    }
  }

  // ── Overlay mode wiring ───────────────────────────────────────────────────
  // The keyboard panel and the touchpad are independent: the panel blocks
  // only its own rectangle, so the desktop area around it still drives the
  // pointer while the panel is open. Closing the panel still releases its
  // held keys before it disappears.

  private closeKeyboardPanel(): void {
    for (const code of this.pressedCodes) {
      this.input(InputAction.Key, code, 0);
      this.sendMods(this.modsAtDown.get(code) ?? 0, 0);
    }
    this.pressedCodes = [];
    this.modsAtDown.clear();
    this.modMask = 0;
    this.keyboardOpen = false;
  }

  private closeTouchpadMode(): void {
    this.mouseClicks.cancelAll();
    this.touchClicks.cancelAll();
    this.pendingTapGroup = -1;
    this.padSequenceGroup = -1;
    this.resetPadGesture();
    this.padLastTapTime = 0;
    this.touchpadEnabled = false;
  }

  private onPadTouch(event: TouchEvent): void {
    if (event.type === TouchType.Cancel) {
      this.mouseClicks.cancelAll();
      this.touchClicks.cancelAll();
      this.pendingTapGroup = -1;
      this.padSequenceGroup = -1;
      this.resetPadGesture();
      this.padLastTapTime = 0;
      return;
    }
    if (event.changedTouches.length === 0) return;
    if (event.touches.length >= 2) {
      this.onPadScrollTouch(event);
      return;
    }
    if (this.padScrolling) {
      if (event.type === TouchType.Down) {
        // Scroll state stranded by a lost lift. A fresh Down starts a clean
        // single-finger gesture, no two-finger judgment.
        this.resetPadGesture();
      } else {
        // Normal scroll end: the fingers dropped below two mid-gesture. The
        // remaining finger starts nothing until a fresh Down.
        const twoFinger = planPadTwoFingerTap(
          Math.abs(this.padScrollAccX) + Math.abs(this.padScrollAccY), this.padScrollFired);
        if (twoFinger >= 0) {
          this.scheduleMouseClick(Date.now(), twoFinger);
        }
        this.padLastTapTime = 0;
        this.resetPadGesture();
        return;
      }
    }
    const touch = event.changedTouches[0];
    if (event.type === TouchType.Down) {
      const now = Date.now();
      // A new tap only continues the previous tap sequence when the finger is
      // still near the previous tap. A second tap on another target starts a
      // fresh sequence. The limits are guest-pixel distances converted to
      // finger vp with the current pointer scale.
      const scale = touchpadPointerScale(this.touchpadSpeed, this.pointerScale());
      const nearArm = planPadTapNear(touch.x, touch.y, this.padTapFx, this.padTapFy,
        TOUCHPAD_DOUBLE_TAP_ARM_DIST_PX / scale);
      const nearClick = planPadTapNear(touch.x, touch.y, this.padTapFx, this.padTapFy,
        TOUCHPAD_DOUBLE_TAP_DIST_PX / scale);
      const armed = nearArm && planPadDragArm(this.padLastTapTime, now);
      const secondTap = nearClick && this.padLastTapTime > 0 &&
        now - this.padLastTapTime <= TOUCHPAD_DOUBLE_CLICK_MS;
      // Resolve the previous single tap before this gesture: an armed second
      // Down cancels it, a different target flushes it at the current
      // pointer, and a click that already fired merely stops being tracked.
      if (this.pendingTapGroup >= 0) {
        if (now < this.pendingTapPressAt) {
          if (armed) this.cancelPendingTap();
          else this.flushPendingTap(now);
        } else {
          this.pendingTapGroup = -1;
        }
      }
      // A new gesture ends any unexecuted edges of the previous double click.
      this.cancelPadSequence();
      this.mouseClicks.flushHeld();
      this.touchClicks.flushHeld();
      this.resetPadGesture();
      this.padDown = true;
      this.padDownX = touch.x;
      this.padDownY = touch.y;
      this.padLastX = touch.x;
      this.padLastY = touch.y;
      this.padDownTime = now;
      this.padDragArmed = armed;
      this.padSecondTap = secondTap;
    } else if (event.type === TouchType.Move) {
      if (!this.padDown) {
        return;
      }
      const dx = touch.x - this.padLastX;
      const dy = touch.y - this.padLastY;
      this.padLastX = touch.x;
      this.padLastY = touch.y;
      // The touchpad is a relative mouse: every finger move is a REL delta.
      // The guest's libinput decides acceleration and screen-edge clamping.
      const scale = touchpadPointerScale(this.touchpadSpeed, this.pointerScale());
      const gx = Math.round(dx * scale);
      const gy = Math.round(dy * scale);
      if (gx !== 0 || gy !== 0) {
        this.input(InputAction.Motion, gx, gy);
      }
      // Second tap of a double-tap: the left button goes down only after the
      // finger actually travels, so a plain one-finger move never drags.
      const moved = Math.abs(touch.x - this.padDownX) + Math.abs(touch.y - this.padDownY);
      if (this.padDragArmed && !this.padDragging && moved >= TOUCHPAD_DRAG_START_VP) {
        this.padDragging = true;
        this.input(InputAction.Button, 0, 1);
      }
    } else if (event.type === TouchType.Up) {
      if (!this.padDown) {
        return;
      }
      const moved = Math.abs(touch.x - this.padDownX) + Math.abs(touch.y - this.padDownY);
      if (this.padDragging) {
        this.releasePadDrag();
        this.padLastTapTime = 0;
        this.resetPadGesture();
        return;
      }
      const now = Date.now();
      const heldMs = now - this.padDownTime;
      const button = planPadTap(heldMs, moved);
      const armed = this.padDragArmed;
      // A second tap inside the double-click window is a click even when its
      // small drift crossed the single-tap slop: the drag threshold, not the
      // tap slop, decides whether this gesture was a drag.
      const doubleClick = this.padSecondTap && moved < TOUCHPAD_DRAG_START_VP;
      hilog.debug(0, 'WineTongInput',
        'pad up held=' + heldMs + ' moved=' + moved.toFixed(1) + ' button=' + button +
        ' armed=' + armed + ' second=' + this.padSecondTap + ' double=' + doubleClick);
      if (armed) {
        // Second tap of a double tap that never became a drag. Its first
        // click was canceled at Down; both halves are scheduled together at
        // the current pointer, so drift between taps cannot split the pair.
        this.scheduleDoubleClick(now);
        this.padLastTapTime = 0;
      } else if (doubleClick) {
        // The first click is already scheduled; add the closing click after
        // the first release and the guest-safe inter-click gap.
        this.scheduleSecondClick(now);
        this.pendingTapGroup = -1;
        this.padLastTapTime = 0;
      } else if (button === 0) {
        this.schedulePendingTap(now);
        this.padLastTapTime = now;
        this.padTapFx = touch.x;
        this.padTapFy = touch.y;
      } else if (button === 1) {
        // Right clicks are not part of the double-tap sequence.
        this.scheduleMouseClick(now, 1);
        this.padLastTapTime = 0;
      } else {
        this.padLastTapTime = 0;
      }
      this.resetPadGesture();
    }
  }

  // Two-finger phase: the second finger cancels a pending tap and enters
  // scroll tracking over the touches' midpoint. Tap-vs-drag is decided once,
  // at lift time, from the stored Down point.
  private onPadScrollTouch(event: TouchEvent): void {
    let midX = 0;
    let midY = 0;
    for (let i = 0; i < event.touches.length; i++) {
      midX += event.touches[i].x;
      midY += event.touches[i].y;
    }
    midX /= event.touches.length;
    midY /= event.touches.length;
    if (!this.padScrolling) {
      // A second finger interrupts any single-finger gesture: release a drag
      // button, drop a pending tap click and end the double-tap sequence
      // before scrolling starts.
      this.cancelPendingTap();
      this.cancelPadSequence();
      this.mouseClicks.flushHeld();
      this.touchClicks.flushHeld();
      this.releasePadDrag();
      this.padDown = false;
      this.padDragArmed = false;
      this.padLastTapTime = 0;
      this.padScrolling = true;
      this.padScrollLastX = midX;
      this.padScrollLastY = midY;
      this.padScrollAccX = 0;
      this.padScrollAccY = 0;
      this.padScrollFired = false;
      return;
    }
    if (event.type !== TouchType.Move) {
      return;
    }
    const plan = planPadScroll(this.padScrollAccX, this.padScrollAccY,
      midX - this.padScrollLastX, midY - this.padScrollLastY);
    this.padScrollLastX = midX;
    this.padScrollLastY = midY;
    this.padScrollAccX = plan.accX;
    this.padScrollAccY = plan.accY;
    if (plan.stepsX !== 0 || plan.stepsY !== 0) {
      this.padScrollFired = true;
      // Signed detent counts go out as REL_HWHEEL/REL_WHEEL (fingers up or
      // left give negative steps; the guest scrolls down or left — content
      // follows the fingers, WineHua's convention).
      this.input(InputAction.Wheel, plan.stepsX, plan.stepsY);
    }
  }

  private keyFace(cap: KeyCap, shiftActive: boolean): ResourceStr {
    return shiftActive && cap.shiftLabel !== '' ? cap.shiftLabel : cap.label;
  }

  @Builder
  keyView($$: KeySpec) {
    Text(this.keyFace($$.cap, $$.shiftActive))
      .fontSize($$.cap.small ? 12 : 15)
      .fontColor(Color.White)
      .textAlign(TextAlign.Center)
      .width('100%')
      .height(KEY_HEIGHT_VP)
      .backgroundColor($$.pressed || $$.latched ? OVERLAY_KEY_ACTIVE : OVERLAY_KEY_BG)
      .borderRadius(8)
      .border({ width: 1, color: OVERLAY_KEY_BORDER })
      .layoutWeight($$.cap.weight)
      .onTouch((event: TouchEvent) => {
        this.onKeyTouch($$.cap, event);
      })
  }

  @Builder
  keyPanel() {
    // Full-size wrapper stays transparent so taps outside the panel reach
    // the desktop; the panel itself blocks its whole area (a tap through the
    // blank space would otherwise click into the guest).
    Column() {
      Column({ space: 4 }) {
        ForEach(KEY_ROWS, (row: KeyCap[]) => {
          Row({ space: 4 }) {
            ForEach(row, (cap: KeyCap) => {
              this.keyView({
                cap: cap,
                pressed: this.pressedCodes.indexOf(cap.code) >= 0,
                latched: cap.mod !== 0 && (this.modMask & cap.mod) !== 0,
                shiftActive: (this.modMask & 1) !== 0
              })
            }, (cap: KeyCap): string => cap.code.toString())
          }
          .width('100%')
        }, (row: KeyCap[], index: number): string => index.toString())
      }
      .width('92%')
      .constraintSize({ maxWidth: KEY_PANEL_MAX_WIDTH_VP })
      .padding({ left: 8, right: 8, top: 6, bottom: 8 })
      .backgroundColor(OVERLAY_PANEL_BG)
      .borderRadius(12)
      .hitTestBehavior(HitTestMode.BLOCK_HIERARCHY)
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.End)
    .alignItems(HorizontalAlign.Center)
    .padding({ bottom: 12 })
    .hitTestBehavior(HitTestMode.Transparent)
  }

  private toggleKeyboard(): void {
    if (this.keyboardOpen) {
      this.closeKeyboardPanel();
    } else {
      this.keyboardOpen = true;
    }
    this.updateSystemPointer();
  }

  private toggleTouchpad(): void {
    if (this.touchpadEnabled) {
      this.closeTouchpadMode();
    } else {
      this.releaseInput();
      this.touchpadEnabled = true;
    }
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.touchpadByDefault = this.touchpadEnabled;
    if (!saveSettings(context, settings)) {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  build() {
    Stack() {
      // The resident guest surface. Never conditional: the launcher shell
      // covers it while the desktop is inactive, and the session keeps
      // presenting underneath.
      XComponent({ type: XComponentType.SURFACE, controller: this.surface })
        .width(fitDesktopSize(this.viewport, this.session.desktopAspect).width || '100%')
        .height(fitDesktopSize(this.viewport, this.session.desktopAspect).height || '100%')
        .offset({ x: this.cornerOffsetX })
        .id(DESKTOP_FOCUS_ID)
        .focusable(true)
        .focusOnTouch(true)
        .onBlur(() => this.releaseInput())
        .onKeyEvent((event: KeyEvent) => {
          const sent = this.input(InputAction.Key, event.keyCode, event.type === KeyType.Down ? 1 : 0);
          if (sent) event.stopPropagation();
          return sent;
        })
        .onHover((hovering: boolean) => {
          this.pointerOverDesktop = hovering;
          this.updateSystemPointer();
          if (!hovering) this.releaseInput();
        })
        .onMouse((event: MouseEvent) => {
          if (event.action === MouseAction.Move || event.action === MouseAction.Press ||
            event.action === MouseAction.Release) this.move(event.x, event.y);
          if (event.action !== MouseAction.Press && event.action !== MouseAction.Release) return;
          const button = event.button === MouseButton.Left ? 0 :
            (event.button === MouseButton.Right ? 1 : (event.button === MouseButton.Middle ? 2 : -1));
          if (button < 0) return;
          if (event.action === MouseAction.Press) this.mousePress(button);
          else this.mouseRelease(button);
        })
        .onAxisEvent((event: AxisEvent) => {
          if (event.action === AxisAction.BEGIN || event.action === AxisAction.UPDATE) {
            this.input(InputAction.Wheel, Math.sign(event.getHorizontalAxisValue()),
              -Math.sign(event.getVerticalAxisValue()));
          }
        })
        .onTouch((event: TouchEvent) => {
          if (!this.desktopActive || event.source !== SourceType.TouchScreen) return;
          if (this.touchpadEnabled) {
            this.onPadTouch(event);
            return;
          }
          // Direct touch uses the absolute pointer: Down places the guest
          // cursor at the finger. Movement under the tap slop leaves it
          // there; crossing the slop presses the left button and follows the
          // finger; a stationary lift clicks at the Down point (left, or
          // right after the long-press window); two fingers scroll at their
          // midpoint.
          if (event.type === TouchType.Cancel) {
            this.releaseInput();
            return;
          }
          if (event.touches.length >= 2) {
            if (this.touchDragging) {
              this.input(InputAction.TouchButton, 0, 0);
            }
            this.touchPending = false;
            this.touchDragging = false;
            this.onTouchScroll(event);
            return;
          }
          if (this.touchScrollActive) {
            // The fingers dropped below two: the scroll ends and the
            // remaining finger starts nothing. A fresh Down (a stranded
            // scroll lost its lifts) continues as a new single-finger touch.
            this.resetTouchScroll();
            if (event.type !== TouchType.Down) return;
          }
          if (event.changedTouches.length === 0) return;
          const touch = event.changedTouches[0];
          if (event.type === TouchType.Down) {
            if (this.touchDragging) {
              // A lift lost by the previous gesture must not keep the button.
              this.input(InputAction.TouchButton, 0, 0);
            }
            this.touchPending = true;
            this.touchDragging = false;
            this.touchDownX = touch.x;
            this.touchDownY = touch.y;
            this.touchDownTime = Date.now();
            const point = this.guestPoint(touch.x, touch.y);
            this.sendPointerAbs(point.x, point.y);
          } else if (event.type === TouchType.Move) {
            if (!this.touchPending && !this.touchDragging) return;
            const moved = Math.abs(touch.x - this.touchDownX) + Math.abs(touch.y - this.touchDownY);
            const point = this.guestPoint(touch.x, touch.y);
            if (this.touchPending && moved >= TOUCHPAD_TAP_SLOP_VP) {
              this.touchPending = false;
              this.touchDragging = true;
              // The cursor is still at the Down point (moves under the slop
              // are not sent), so press there and then follow the finger.
              this.input(InputAction.TouchButton, 0, 1);
              this.sendPointerAbs(point.x, point.y);
            } else if (this.touchDragging) {
              this.sendPointerAbs(point.x, point.y);
            }
          } else if (event.type === TouchType.Up) {
            if (this.touchDragging) {
              const point = this.guestPoint(touch.x, touch.y);
              this.sendPointerAbs(point.x, point.y);
              this.input(InputAction.TouchButton, 0, 0);
            } else if (this.touchPending) {
              const moved = Math.abs(touch.x - this.touchDownX) + Math.abs(touch.y - this.touchDownY);
              const heldMs = Date.now() - this.touchDownTime;
              const button = planPadTap(heldMs, moved);
              hilog.debug(0, 'WineTongInput',
                'touch up held=' + heldMs + ' moved=' + moved.toFixed(1) + ' button=' + button);
              if (button >= 0) {
                const point = this.guestPoint(touch.x, touch.y);
                this.scheduleTouchClick(Date.now(), point.x, point.y, button);
              }
            }
            this.touchPending = false;
            this.touchDragging = false;
          }
        })
      DesktopToolbar({
        visible: this.desktopActive && this.session.phase === SessionPhase.Desktop,
        viewportWidth: this.viewport.width,
        viewportHeight: this.viewport.height,
        keyboardOpen: this.keyboardOpen,
        touchpadEnabled: this.touchpadEnabled,
        onHome: (): void => {
          this.releaseInput();
          this.desktopActive = false;
        },
        onKeyboard: (): void => { this.toggleKeyboard(); },
        onTouchpad: (): void => { this.toggleTouchpad(); }
      })
      if (this.desktopActive && this.session.phase === SessionPhase.Desktop && this.keyboardOpen) {
        this.keyPanel()
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor(Color.Black)
    .onAreaChange((_oldValue: Area, newValue: Area) => {
      this.onViewportChange(newValue.width as number, newValue.height as number);
    })
  }
}
