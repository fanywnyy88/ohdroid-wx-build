// Desktop floating bar, aligned with WineHua's FloatingBar (components/
// FloatingBar.ets, 1.0.32 b55b2f5): a 44 vp collapsed ball that expands into
// a black, half-transparent pill of 40 vp circular icon buttons. The bar is
// anchored to the top-right at 40% of the viewport height with a 10 vp right
// margin, and a pan drags it in both states while every point stays inside
// the viewport. WineTong keeps its own tool set (home, keyboard, touchpad) —
// the input settings WineHua opens from its gear live in this app's launcher
// instead.
const BALL: number = 44;
const ACTION: number = 40;
const SPACING: number = 4;
const PADDING_H: number = 6;
const BAR_HEIGHT: number = BALL + 8;
const MARGIN_RIGHT: number = 10;
// Fixed dark palette over the guest picture, WineHua's FloatingBar values:
// the picture does not follow the app theme, so no theme-aware colors here.
const ACTIVE_BG: string = '#FF7DB8FF';

interface DesktopTool {
  icon: Resource;
  label: Resource;
  active: boolean;
  onClick: () => void;
}

@Component
export struct DesktopToolbar {
  @Prop visible: boolean = false;
  @Prop viewportWidth: number = 0;
  @Prop viewportHeight: number = 0;
  @Prop keyboardOpen: boolean = false;
  @Prop touchpadEnabled: boolean = false;
  onHome: () => void = () => {};
  onKeyboard: () => void = () => {};
  onTouchpad: () => void = () => {};
  @State private expanded: boolean = false;
  @State private offsetX: number = 0;
  @State private offsetY: number = 0;
  private panStartX: number = 0;
  private panStartY: number = 0;

  // WineHua places the bar's top at 40% of the screen height.
  private baseTop(): number {
    const height = this.viewportHeight > 0 ? this.viewportHeight : 640;
    return height * 0.4 - BALL / 2;
  }

  private barWidth(): number {
    if (!this.expanded) return BALL;
    // The collapse handle shares the same ACTION
    // width.
    const actions = 3;
    return 2 * PADDING_H + (actions + 1) * ACTION + actions * SPACING;
  }

  private barHeight(): number {
    return this.expanded ? BAR_HEIGHT : BALL;
  }

  private positionX(): number {
    return this.viewportWidth - MARGIN_RIGHT - this.barWidth() + this.offsetX;
  }

  private positionY(): number {
    return this.baseTop() + this.offsetY;
  }

  // Offsets are relative to the top-right anchor; clamping keeps the whole
  // bar inside the viewport, WineHua's FloatingBar pan rule.
  private clampOffsets(candidateX: number, candidateY: number): void {
    const width = this.viewportWidth > 0 ? this.viewportWidth : 360;
    const height = this.viewportHeight > 0 ? this.viewportHeight : 640;
    const barW = this.barWidth();
    const barH = this.barHeight();
    const initialLeft = width - MARGIN_RIGHT - barW;
    const initialTop = this.baseTop();
    this.offsetX = Math.min(Math.max(candidateX, -initialLeft), width - barW - initialLeft);
    this.offsetY = Math.min(Math.max(candidateY, -initialTop), height - barH - initialTop);
  }

  @Builder
  tool($$: DesktopTool) {
    Column() {
      SymbolGlyph($$.icon)
        .fontSize(20)
        .fontColor([Color.White])
    }
    .width(ACTION)
    .height(ACTION)
    .justifyContent(FlexAlign.Center)
    .borderRadius(ACTION / 2)
    .backgroundColor($$.active ? ACTIVE_BG : Color.Transparent)
    .accessibilityText($$.label)
    .accessibilitySelected($$.active)
    .onClick($$.onClick)
  }

  @Builder
  collapse() {
    Column() {
      SymbolGlyph($r('sys.symbol.chevron_right'))
        .fontSize(20)
        .fontColor([Color.White])
    }
    .width(ACTION)
    .height(ACTION)
    .justifyContent(FlexAlign.Center)
    .borderRadius(ACTION / 2)
    .backgroundColor(Color.Transparent)
    .accessibilityText($r('app.string.desktop_toolbar_collapse'))
    .onClick(() => { this.expanded = false; })
  }

  build() {
    Column() {
      if (!this.expanded) {
        Column() {
          SymbolGlyph($r('sys.symbol.chevron_left'))
            .fontSize(20)
            .fontColor([Color.White])
        }
        .width(BALL)
        .height(BALL)
        .justifyContent(FlexAlign.Center)
        .borderRadius(BALL / 2)
        .backgroundColor(Color.Black)
        .opacity(0.45)
        .shadow({ radius: 8, color: '#66000000', offsetX: 0, offsetY: 2 })
        .accessibilityText($r('app.string.desktop_toolbar_expand'))
        .onClick(() => { this.expanded = true; })
      } else {
        Row({ space: SPACING }) {
          this.tool({
            icon: $r('sys.symbol.square_grid_2x2'), label: $r('app.string.desktop_toolbar_home'),
            active: false, onClick: () => {
              this.expanded = false;
              this.onHome();
            }
          })
          this.tool({
            icon: $r('sys.symbol.keyboard_square'), label: $r('app.string.desktop_toolbar_keyboard'),
            active: this.keyboardOpen, onClick: this.onKeyboard
          })
          this.tool({
            icon: $r('sys.symbol.hand_draw'), label: $r('app.string.desktop_toolbar_touchpad'),
            active: this.touchpadEnabled, onClick: this.onTouchpad
          })
          this.collapse()
        }
        .padding({ left: PADDING_H, right: PADDING_H })
        .height(BAR_HEIGHT)
        .borderRadius(BAR_HEIGHT / 2)
        .backgroundColor(Color.Black)
        .opacity(0.55)
        .shadow({ radius: 8, color: '#66000000', offsetX: 0, offsetY: 2 })
      }
    }
    .position({ x: this.positionX(), y: this.positionY() })
    .hitTestBehavior(this.visible ? HitTestMode.BLOCK_HIERARCHY : HitTestMode.None)
    .visibility(this.visible ? Visibility.Visible : Visibility.None)
    .gesture(
      PanGesture({ fingers: 1, distance: 6 })
        .onActionStart(() => {
          this.panStartX = this.offsetX;
          this.panStartY = this.offsetY;
        })
        .onActionUpdate((event: GestureEvent) => {
          this.clampOffsets(this.panStartX + event.offsetX, this.panStartY + event.offsetY);
        })
    )
  }
}
