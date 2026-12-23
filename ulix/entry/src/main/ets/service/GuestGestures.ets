// Touch gestures for the guest desktop: a touchpad that keeps its own
// cursor and direct touch that maps the finger to guest pixels. The machines
// consume ArkUI touch events and emit guest input actions through a sender;
// the page owns the terminal channel and decides when input is accepted.
import {
  DEFAULT_TOUCHPAD_SPEED,
  GuestPointPlan,
  PadCursorPlan,
  PadScrollPlan,
  planPadCursor,
  planPadDragArm,
  planPadScroll,
  planPadTap,
  planPadTwoFingerTap,
  touchpadPointerScale,
  hostToGuestPointerScale,
  mapTouchToGuest,
  TOUCHPAD_TAP_SLOP_VP,
} from './TouchpadPlan';

export enum InputAction { Key, Motion, Wheel, Button, ReleaseAll, MotionAbs, TouchButton }

// Every action passes through the sender; it returns false when the desktop
// rejects input.
export type InputSender = (action: InputAction, first: number, second: number) => boolean;

// The geometry of one frame: the surface in vp and the guest screen in px.
export class GestureFrame {
  surfaceWidthVp: number = 0;
  surfaceHeightVp: number = 0;
  guestWidth: number = 0;
  guestHeight: number = 0;
  touchpadSpeed: number = DEFAULT_TOUCHPAD_SPEED;
}

// A tap holds its button briefly so the guest sees a press and a release.
const CLICK_HOLD_MS = 80;

export class GuestGestures {
  private readonly frame: GestureFrame = new GestureFrame();
  private pulseTimer: number = -1;
  private pulseButton: number = -1;
  // Touchpad: a host-tracked absolute cursor in guest px.
  private padDown: boolean = false;
  private padDownX: number = 0;
  private padDownY: number = 0;
  private padLastX: number = 0;
  private padLastY: number = 0;
  private padDownTime: number = 0;
  private padVcX: number = 0;
  private padVcY: number = 0;
  private padVcInit: boolean = false;
  private padLastTapTime: number = 0;
  private padDragArmed: boolean = false;
  private padDragging: boolean = false;
  private padScrolling: boolean = false;
  private padScrollLastX: number = 0;
  private padScrollLastY: number = 0;
  private padScrollAccX: number = 0;
  private padScrollAccY: number = 0;
  private padScrollFired: boolean = false;
  // Direct touch: an absolute pointer at the finger.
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

  // Update before handling an event; the surface and the settings may have
  // changed since the previous one.
  setFrame(surfaceWidthVp: number, surfaceHeightVp: number, guestWidth: number, guestHeight: number,
    touchpadSpeed: number): void {
    this.frame.surfaceWidthVp = surfaceWidthVp;
    this.frame.surfaceHeightVp = surfaceHeightVp;
    this.frame.guestWidth = guestWidth;
    this.frame.guestHeight = guestHeight;
    this.frame.touchpadSpeed = touchpadSpeed;
  }

  // Forget every gesture and release a held button, including a cancelled
  // touch; the caller sends ReleaseAll to the guest afterwards when the
  // session is running.
  reset(send: InputSender): void {
    this.flushPulse(send);
    this.releasePadDrag(send);
    this.resetPadGesture();
    this.resetTouchScroll();
    this.padLastTapTime = 0;
    this.touchPending = false;
    this.touchDragging = false;
  }

  // A new session starts with the cursor in the middle of the guest screen.
  resetCursor(): void {
    this.padVcInit = false;
    this.padLastTapTime = 0;
  }

  flushPulse(send: InputSender): void {
    if (this.pulseTimer >= 0) {
      clearTimeout(this.pulseTimer);
      this.pulseTimer = -1;
    }
    if (this.pulseButton >= 0) {
      const button = this.pulseButton;
      this.pulseButton = -1;
      send(InputAction.TouchButton, button, 0);
    }
  }

  // Cancelled touches never reach these; the page routes them to reset().
  pad(event: TouchEvent, send: InputSender): void {
    if (event.changedTouches.length === 0) return;
    if (event.touches.length >= 2) {
      this.padScroll(event, send);
      return;
    }
    if (this.padScrolling) {
      if (event.type === TouchType.Down) {
        this.resetPadGesture();
      } else {
        const twoFinger = planPadTwoFingerTap(
          Math.abs(this.padScrollAccX) + Math.abs(this.padScrollAccY), this.padScrollFired);
        if (twoFinger >= 0) {
          this.padClick(twoFinger, Math.round(this.padVcX), Math.round(this.padVcY), send);
        }
        this.padLastTapTime = 0;
        this.resetPadGesture();
        return;
      }
    }
    const touch = event.changedTouches[0];
    if (event.type === TouchType.Down) {
      this.resetPadGesture();
      this.padDown = true;
      this.padDownX = touch.x;
      this.padDownY = touch.y;
      this.padLastX = touch.x;
      this.padLastY = touch.y;
      this.padDownTime = Date.now();
      if (!this.padVcInit) {
        this.padVcX = this.frame.guestWidth / 2;
        this.padVcY = this.frame.guestHeight / 2;
        this.padVcInit = true;
      }
      this.sendPointerAbs(Math.round(this.padVcX), Math.round(this.padVcY), send);
      this.padDragArmed = planPadDragArm(this.padLastTapTime, this.padDownTime);
      if (this.padDragArmed) {
        // The second tap of a double tap holds the left button from the
        // moment it lands. Waiting for the tap slop would consume the first
        // part of the drag and make the object jump.
        this.padDragging = true;
        this.padLastTapTime = 0;
        this.emit(InputAction.TouchButton, 0, 1, send);
      }
    } else if (event.type === TouchType.Move) {
      if (!this.padDown) return;
      const dx = touch.x - this.padLastX;
      const dy = touch.y - this.padLastY;
      this.padLastX = touch.x;
      this.padLastY = touch.y;
      const plan: PadCursorPlan = planPadCursor(this.padVcX, this.padVcY, dx, dy,
        touchpadPointerScale(this.frame.touchpadSpeed, this.pointerScale()),
        this.frame.guestWidth, this.frame.guestHeight);
      this.padVcX = plan.x;
      this.padVcY = plan.y;
      this.sendPointerAbs(Math.round(this.padVcX), Math.round(this.padVcY), send);
    } else if (event.type === TouchType.Up) {
      if (!this.padDown) return;
      const moved = Math.abs(touch.x - this.padDownX) + Math.abs(touch.y - this.padDownY);
      if (this.padDragging) {
        this.releasePadDrag(send);
        this.padLastTapTime = 0;
        this.resetPadGesture();
        return;
      }
      const heldMs = Date.now() - this.padDownTime;
      const button = planPadTap(heldMs, moved);
      if (button >= 0) {
        this.padClick(button, Math.round(this.padVcX), Math.round(this.padVcY), send);
        this.padLastTapTime = button === 0 ? Date.now() : 0;
      } else {
        this.padLastTapTime = 0;
      }
      this.resetPadGesture();
    }
  }

  direct(event: TouchEvent, send: InputSender): void {
    if (event.touches.length >= 2) {
      if (this.touchDragging) {
        this.emit(InputAction.TouchButton, 0, 0, send);
      }
      this.touchPending = false;
      this.touchDragging = false;
      this.touchScroll(event, send);
      return;
    }
    if (this.touchScrollActive) {
      this.resetTouchScroll();
      if (event.type !== TouchType.Down) return;
    }
    if (event.changedTouches.length === 0) return;
    const touch = event.changedTouches[0];
    if (event.type === TouchType.Down) {
      if (this.touchDragging) {
        this.emit(InputAction.TouchButton, 0, 0, send);
      }
      this.touchPending = true;
      this.touchDragging = false;
      this.touchDownX = touch.x;
      this.touchDownY = touch.y;
      this.touchDownTime = Date.now();
      const point = this.guestPoint(touch.x, touch.y);
      this.sendPointerAbs(point.x, point.y, send);
    } else if (event.type === TouchType.Move) {
      if (!this.touchPending && !this.touchDragging) return;
      const moved = Math.abs(touch.x - this.touchDownX) + Math.abs(touch.y - this.touchDownY);
      const point = this.guestPoint(touch.x, touch.y);
      if (this.touchPending && moved >= TOUCHPAD_TAP_SLOP_VP) {
        this.touchPending = false;
        this.touchDragging = true;
        this.emit(InputAction.TouchButton, 0, 1, send);
        this.sendPointerAbs(point.x, point.y, send);
      } else if (this.touchDragging) {
        this.sendPointerAbs(point.x, point.y, send);
      }
    } else if (event.type === TouchType.Up) {
      if (this.touchDragging) {
        const point = this.guestPoint(touch.x, touch.y);
        this.sendPointerAbs(point.x, point.y, send);
        this.emit(InputAction.TouchButton, 0, 0, send);
      } else if (this.touchPending) {
        const moved = Math.abs(touch.x - this.touchDownX) + Math.abs(touch.y - this.touchDownY);
        const heldMs = Date.now() - this.touchDownTime;
        const button = planPadTap(heldMs, moved);
        if (button >= 0) {
          const point = this.guestPoint(touch.x, touch.y);
          this.padClick(button, point.x, point.y, send);
        }
      }
      this.touchPending = false;
      this.touchDragging = false;
    }
  }

  // A tap holds its button briefly so the guest sees a press and a release;
  // the next action releases it early.
  private emit(action: InputAction, first: number, second: number, send: InputSender): boolean {
    this.flushPulse(send);
    return send(action, first, second);
  }

  private pointerScale(): number {
    return hostToGuestPointerScale(this.frame.guestWidth, this.frame.surfaceWidthVp);
  }

  private guestPoint(x: number, y: number): GuestPointPlan {
    return mapTouchToGuest(x, y, this.frame.surfaceWidthVp, this.frame.surfaceHeightVp,
      this.frame.guestWidth, this.frame.guestHeight);
  }

  private sendPointerAbs(x: number, y: number, send: InputSender): void {
    this.emit(InputAction.MotionAbs, x, y, send);
  }

  private releasePadDrag(send: InputSender): void {
    if (this.padDragging) {
      this.emit(InputAction.TouchButton, 0, 0, send);
      this.padDragging = false;
    }
  }

  private resetPadGesture(): void {
    this.padDown = false;
    this.padDragArmed = false;
    this.padScrolling = false;
    this.padScrollAccX = 0;
    this.padScrollAccY = 0;
    this.padScrollFired = false;
  }

  private resetTouchScroll(): void {
    this.touchScrollActive = false;
    this.touchScrollAccX = 0;
    this.touchScrollAccY = 0;
  }

  private padClick(button: number, x: number, y: number, send: InputSender): void {
    this.flushPulse(send);
    if (!send(InputAction.MotionAbs, x, y)) return;
    if (!send(InputAction.TouchButton, button, 1)) return;
    this.pulseButton = button;
    this.pulseTimer = setTimeout(() => {
      this.flushPulse(send);
    }, CLICK_HOLD_MS);
  }

  // Two fingers scroll: the midpoint moves become wheel steps.
  private touchScroll(event: TouchEvent, send: InputSender): void {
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
      const point = this.guestPoint(midX, midY);
      this.sendPointerAbs(point.x, point.y, send);
      return;
    }
    if (event.type !== TouchType.Move) return;
    const plan = planPadScroll(this.touchScrollAccX, this.touchScrollAccY,
      midX - this.touchScrollLastX, midY - this.touchScrollLastY);
    this.touchScrollLastX = midX;
    this.touchScrollLastY = midY;
    this.touchScrollAccX = plan.accX;
    this.touchScrollAccY = plan.accY;
    if (plan.stepsX !== 0 || plan.stepsY !== 0) {
      this.emit(InputAction.Wheel, plan.stepsX, plan.stepsY, send);
    }
  }

  // Touchpad scrolling: the gesture ends on a two-finger tap (right click)
  // when the fingers never moved.
  private padScroll(event: TouchEvent, send: InputSender): void {
    let midX = 0;
    let midY = 0;
    for (let i = 0; i < event.touches.length; i++) {
      midX += event.touches[i].x;
      midY += event.touches[i].y;
    }
    midX /= event.touches.length;
    midY /= event.touches.length;
    if (!this.padScrolling) {
      this.releasePadDrag(send);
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
    if (event.type !== TouchType.Move) return;
    const plan: PadScrollPlan = planPadScroll(this.padScrollAccX, this.padScrollAccY,
      midX - this.padScrollLastX, midY - this.padScrollLastY);
    this.padScrollLastX = midX;
    this.padScrollLastY = midY;
    this.padScrollAccX = plan.accX;
    this.padScrollAccY = plan.accY;
    if (plan.stepsX !== 0 || plan.stepsY !== 0) {
      this.padScrollFired = true;
      this.emit(InputAction.Wheel, plan.stepsX, plan.stepsY, send);
    }
  }
}
