// SPDX-License-Identifier: GPL-2.0-or-later
// The running session keeps only Android's hardware keys on the screen edge,
// shaped as Andarium draws them: closed, a power key and a volume rocker as a
// pair of slim glass keys; tapped, they swell in place into two columns, with
// Settings and Back/Home beside them. The keys send HarmonyOS key codes; the
// native frontend maps them to the evdev codes Android's key layout reads.
import { curves } from '@kit.ArkUI';
import { HarmonyKey, SessionModel } from '../model/SessionModel';
import { Theme } from './ProductUI';

const IDLE_MS: number = 3000;
const IDLE_OPACITY: number = 0.6;

// AndariumCore SideKeysPlacement: the closed keys' touch frame and the two
// glass keys inside it.
const CLOSED_FRAME_WIDTH: number = 36;
const CLOSED_FRAME_HEIGHT: number = 124;
const CLOSED_EDGE_INSET: number = 3;
const GLASS_WIDTH: number = 9;
const POWER_HEIGHT: number = 30;
const ROCKER_HEIGHT: number = 58;
const CLOSED_GAP: number = 6;
const CLOSED_KEEP: number = 70;

// AndariumCore OpenKeysPlacement: Power and the volume rocker beside the
// edge, Settings and Back/Home in the column next to them.
const KEY_WIDTH: number = 52;
const KEY_HEIGHT: number = 62;
const ROW_GAP: number = 10;
const COLUMN_GAP: number = 8;
const EDGE_GAP: number = 8;
const OPEN_WIDTH: number = KEY_WIDTH * 2 + COLUMN_GAP;
const OPEN_HEIGHT: number = KEY_HEIGHT * 3 + ROW_GAP;
const OPEN_KEEP: number = 118;
const SHADE_SIZE: number = 600;
const PAIR_DIVIDER: number = 1.5;

// Where the keys start on the edge, as a fraction of the frame's height.
const FRACTION: number = 0.32;

const KEY_FILL: string = '#F2FFFFFF';
const KEY_TEXT: string = '#0B0D0F';
const GLASS_FILL: string = '#E6FFFFFF';
const KEY_SHADOW: ShadowOptions = { radius: 3, color: '#59000000', offsetX: -1, offsetY: 0 };
const DIVIDER_COLOR: string = '#2E000000';

@Component
export struct SideKeys {
  @ObjectLink model: SessionModel;
  @Prop areaHeight: number;
  // PC window state: the running session is maximized immersive, and this
  // key leaves it for the floating window (and enters it again).
  @Prop fullscreen: boolean = false;
  @Prop pcWindow: boolean = false;
  onToggleFullscreen: () => void = () => {};
  onSettings: () => void = () => {};
  @State private idle: boolean = false;
  private idleTimer: number = -1;

  aboutToAppear(): void {
    this.resetIdle();
  }

  aboutToDisappear(): void {
    if (this.idleTimer >= 0) clearTimeout(this.idleTimer);
  }

  build() {
    Stack() {
      if (this.model.sideKeysOpen) {
        this.openKeys()
      } else {
        this.closedKeys()
      }
    }
    .width(this.frameWidth())
    .height(this.frameHeight())
    // Margin places the frame in the parent's layout, so the keys take touches
    // where they are drawn.
    .margin({
      top: this.centreY() - this.frameHeight() / 2,
      right: this.model.sideKeysOpen ? EDGE_GAP : 0,
    })
    // The frame's size and place change with the spring; the idle fade below
    // is set after the modifier so it keeps its own timing.
    .animation({ curve: curves.springMotion(0.36, 0.78), duration: 150 })
    .opacity(this.frameOpacity())
  }

  @Builder
  closedKeys() {
    Column({ space: CLOSED_GAP }) {
      this.glassKey(POWER_HEIGHT)
      this.glassKey(ROCKER_HEIGHT)
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.End)
    .padding({ right: CLOSED_EDGE_INSET })
    .onClick(() => {
      this.setOpen(true);
    })
    .transition(TransitionEffect.OPACITY.animation({ duration: 120 }))
  }

  @Builder
  glassKey(height: number) {
    Column()
      .width(GLASS_WIDTH)
      .height(height)
      .backgroundColor(GLASS_FILL)
      .borderRadius(GLASS_WIDTH / 2)
      .shadow(KEY_SHADOW)
  }

  @Builder
  openKeys() {
    Stack() {
      // A soft shade behind the group keeps it legible over any screen. It
      // takes no touch: one beside the keys reaches the guest, which closes
      // them.
      Column()
        .width(SHADE_SIZE)
        .height(SHADE_SIZE)
        .radialGradient({
          center: [SHADE_SIZE / 2, SHADE_SIZE / 2],
          radius: SHADE_SIZE / 2,
          colors: [['#80000000', 0], ['#29000000', 0.55], ['#00000000', 1]],
        })
        .position({
          x: this.panelWidth() + EDGE_GAP - SHADE_SIZE / 2,
          y: OPEN_HEIGHT / 2 - SHADE_SIZE / 2,
        })
        .hitTestBehavior(HitTestMode.None)

      Row({ space: COLUMN_GAP }) {
        if (this.pcWindow) {
          this.windowColumn()
        }
        this.guestColumn()
        this.powerColumn()
      }
      .width(this.panelWidth())
      .height('100%')
    }
    .width(this.panelWidth())
    .height(OPEN_HEIGHT)
    .transition(TransitionEffect.asymmetric(
      TransitionEffect.scale({ x: 0.6, y: 0.6, centerX: '100%', centerY: '50%' })
        .combine(TransitionEffect.OPACITY)
        .animation({ curve: curves.springMotion(0.34, 0.75), duration: 340 }),
      TransitionEffect.OPACITY.animation({ duration: 120 })))
  }

  @Builder
  windowColumn() {
    Column({ space: ROW_GAP }) {
      this.fullscreenKey()
    }
  }

  // PC: leave the immersive window for the floating one; the same key enters
  // it again. Only the running session shows the side keys at all.
  @Builder
  fullscreenKey() {
    Stack() {
      SymbolGlyph(this.fullscreen ? $r('sys.symbol.exit_full_screen') :
        $r('sys.symbol.full_screen_fill'))
        .fontSize(20)
        .fontWeight(FontWeight.Medium)
        .fontColor([KEY_TEXT])
    }
    .width(KEY_WIDTH)
    .height(KEY_HEIGHT)
    .backgroundColor(KEY_FILL)
    .borderRadius(KEY_WIDTH / 2)
    .shadow(KEY_SHADOW)
    .onTouch((event: TouchEvent) => {
      if (event.type === TouchType.Up) {
        this.setOpen(false);
        setTimeout(() => {
          this.onToggleFullscreen();
        }, 150);
      }
    })
  }

  @Builder
  guestColumn() {
    Column({ space: ROW_GAP }) {
      this.settingsKey()
      this.keyPair($r('sys.symbol.arrowtriangle_left_fill'), HarmonyKey.Back,
        $r('sys.symbol.circle_fill'), HarmonyKey.Home)
    }
  }

  @Builder
  powerColumn() {
    Column({ space: ROW_GAP }) {
      this.powerKey()
      this.keyPair($r('sys.symbol.plus'), HarmonyKey.VolumeUp,
        $r('sys.symbol.minus'), HarmonyKey.VolumeDown)
    }
  }

  // Power: tap to press. Its light says the guest's screen is on, which it is
  // for the whole running session.
  @Builder
  powerKey() {
    Stack() {
      Column({ space: 3 }) {
        SymbolGlyph($r('sys.symbol.power'))
          .fontSize(20)
          .fontWeight(FontWeight.Medium)
          .fontColor([KEY_TEXT])
        Column()
          .width(5)
          .height(5)
          .borderRadius(2.5)
          .backgroundColor(Theme.accent)
      }
      .alignItems(HorizontalAlign.Center)
    }
    .width(KEY_WIDTH)
    .height(KEY_HEIGHT)
    .backgroundColor(KEY_FILL)
    .borderRadius(KEY_WIDTH / 2)
    .shadow(KEY_SHADOW)
    .onTouch((event: TouchEvent) => {
      if (event.type === TouchType.Down) {
        this.model.sendKey(HarmonyKey.Power, true);
      } else if (event.type === TouchType.Up || event.type === TouchType.Cancel) {
        this.model.sendKey(HarmonyKey.Power, false);
      }
    })
  }

  @Builder
  settingsKey() {
    Stack() {
      SymbolGlyph($r('sys.symbol.gearshape'))
        .fontSize(20)
        .fontWeight(FontWeight.Medium)
        .fontColor([KEY_TEXT])
    }
    .width(KEY_WIDTH)
    .height(KEY_HEIGHT)
    .backgroundColor(KEY_FILL)
    .borderRadius(KEY_WIDTH / 2)
    .shadow(KEY_SHADOW)
    .onTouch((event: TouchEvent) => {
      if (event.type === TouchType.Up) {
        this.setOpen(false);
        setTimeout(() => {
          this.onSettings();
        }, 150);
      }
    })
  }

  // Two keys in one capsule, like a volume rocker.
  @Builder
  keyPair(topSymbol: Resource, topCode: number, bottomSymbol: Resource, bottomCode: number) {
    Column() {
      this.pairKey(topSymbol, topCode)
      Column()
        .width(22)
        .height(PAIR_DIVIDER)
        .backgroundColor(DIVIDER_COLOR)
      this.pairKey(bottomSymbol, bottomCode)
    }
    .width(KEY_WIDTH)
    .height(KEY_HEIGHT * 2)
    .backgroundColor(KEY_FILL)
    .borderRadius(KEY_WIDTH / 2)
    .shadow(KEY_SHADOW)
  }

  @Builder
  pairKey(symbol: Resource, code: number) {
    Stack() {
      SymbolGlyph(symbol)
        .fontSize(19)
        .fontWeight(FontWeight.Medium)
        .fontColor([KEY_TEXT])
    }
    .width('100%')
    .height((KEY_HEIGHT * 2 - PAIR_DIVIDER) / 2)
    .onTouch((event: TouchEvent) => {
      if (event.type === TouchType.Down) {
        this.model.sendKey(code, true);
      } else if (event.type === TouchType.Up || event.type === TouchType.Cancel) {
        this.model.sendKey(code, false);
      }
    })
  }

  private panelWidth(): number {
    return this.pcWindow ? OPEN_WIDTH + KEY_WIDTH + COLUMN_GAP : OPEN_WIDTH;
  }

  private frameWidth(): number {
    return this.model.sideKeysOpen ? this.panelWidth() : CLOSED_FRAME_WIDTH;
  }

  private frameHeight(): number {
    return this.model.sideKeysOpen ? OPEN_HEIGHT : CLOSED_FRAME_HEIGHT;
  }

  private centreY(): number {
    const height = this.areaHeight > 0 ? this.areaHeight : 800;
    const keep = this.model.sideKeysOpen ? OPEN_KEEP : CLOSED_KEEP;
    return Math.min(Math.max(height * FRACTION, keep), height - keep);
  }

  private frameOpacity(): number {
    if (this.model.sideKeysOpen) return 1;
    return this.idle ? IDLE_OPACITY : 1;
  }

  private setOpen(open: boolean): void {
    if (open) {
      if (this.idleTimer >= 0) clearTimeout(this.idleTimer);
      animateTo({ duration: 150, curve: Curve.EaseOut }, () => {
        this.idle = false;
      });
    }
    animateTo({ curve: curves.springMotion(0.36, 0.78) }, () => {
      this.model.sideKeysOpen = open;
    });
    if (!open) this.resetIdle();
  }

  private resetIdle(): void {
    if (this.idleTimer >= 0) clearTimeout(this.idleTimer);
    animateTo({ duration: 150, curve: Curve.EaseOut }, () => {
      this.idle = false;
    });
    this.idleTimer = setTimeout(() => {
      if (this.model.sideKeysOpen) return;
      animateTo({ duration: 600, curve: Curve.EaseOut }, () => {
        this.idle = true;
      });
    }, IDLE_MS);
  }
}
