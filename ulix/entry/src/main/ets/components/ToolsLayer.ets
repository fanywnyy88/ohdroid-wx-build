// The floating tools: a collapsed ball that expands into a bar with the
// touchpad toggle, the keyboard toggle, settings and collapse. The layer is
// draggable; its normalized position and collapsed state live in the shared
// settings object, which the page persists.
import { DesktopSettings } from '../service/DesktopSettings';

const TOOL_BALL_VP: number = 44;
const TOOL_BAR_HEIGHT_VP: number = 48;
const TOOL_BUTTON_VP: number = 40;
const TOOL_GAP_VP: number = 4;
const TOOL_PADDING_VP: number = 4;
const TOOL_MARGIN_VP: number = 12;
const TOOL_BUTTON_COUNT: number = 4;
const TOOL_ACTIVE_BG: string = '#FF7DB8FF';

interface ToolsButtonSpec {
  icon: Resource;
  label: string;
  active: boolean;
  onTap: () => void;
}

@Component
export struct ToolsLayer {
  @ObjectLink settings: DesktopSettings;
  @Prop touchpadActive: boolean;
  @Prop keyboardOpen: boolean;
  // The layer covers the desktop rectangle, which narrows for the corner
  // inset, so the saved normalized position stays relative to the guest
  // screen rather than the page.
  @Prop desktopInset: boolean;
  @Prop desktopWidthVp: number;
  @Prop desktopHeightVp: number;
  @Prop desktopOffsetVp: number;
  // The page size in px bounds the ball.
  @Prop surfaceWidth: number;
  @Prop surfaceHeight: number;
  onToggleTouchpad: () => void = () => {};
  onToggleKeyboard: () => void = () => {};
  onSettings: () => void = () => {};
  // Collapsing returns focus to the desktop.
  onCollapse: () => void = () => {};
  onPersist: () => void = () => {};
  private dragNormX: number = 0;
  private dragNormY: number = 0;
  private dragMoved: boolean = false;

  private widthVp(): number {
    return this.settings.toolsCollapsed ? TOOL_BALL_VP :
      TOOL_BUTTON_COUNT * TOOL_BUTTON_VP + (TOOL_BUTTON_COUNT - 1) * TOOL_GAP_VP + 2 * TOOL_PADDING_VP;
  }

  private heightVp(): number {
    return this.settings.toolsCollapsed ? TOOL_BALL_VP : TOOL_BAR_HEIGHT_VP;
  }

  private leftVp(): number {
    const ui = this.getUIContext();
    const width = ui.vp2px(this.widthVp());
    const margin = ui.vp2px(TOOL_MARGIN_VP);
    const maxX = Math.max(margin, this.surfaceWidth - width - margin);
    const x = Math.min(Math.max(this.settings.toolsNormX * this.surfaceWidth - width / 2, margin), maxX);
    return ui.px2vp(x);
  }

  private topVp(): number {
    const ui = this.getUIContext();
    const height = ui.vp2px(this.heightVp());
    const margin = ui.vp2px(TOOL_MARGIN_VP);
    const maxY = Math.max(margin, this.surfaceHeight - height - margin);
    const y = Math.min(Math.max(this.settings.toolsNormY * this.surfaceHeight - height / 2, margin), maxY);
    return ui.px2vp(y);
  }

  private expand(): void {
    if (!this.settings.toolsCollapsed) return;
    this.settings.toolsCollapsed = false;
    this.onPersist();
  }

  private collapse(): void {
    this.settings.toolsCollapsed = true;
    this.onPersist();
    this.onCollapse();
  }

  private beginPan(): void {
    this.dragNormX = this.settings.toolsNormX;
    this.dragNormY = this.settings.toolsNormY;
    this.dragMoved = false;
  }

  private updatePan(ev: GestureEvent): void {
    this.dragMoved = true;
    const ui = this.getUIContext();
    const width = ui.vp2px(this.widthVp());
    const height = ui.vp2px(this.heightVp());
    const margin = ui.vp2px(TOOL_MARGIN_VP);
    const halfWidth = width / 2;
    const halfHeight = height / 2;
    const centerX = this.dragNormX * this.surfaceWidth + ui.vp2px(ev.offsetX);
    const centerY = this.dragNormY * this.surfaceHeight + ui.vp2px(ev.offsetY);
    const minX = margin + halfWidth;
    const minY = margin + halfHeight;
    const maxX = Math.max(minX, this.surfaceWidth - margin - halfWidth);
    const maxY = Math.max(minY, this.surfaceHeight - margin - halfHeight);
    const x = this.surfaceWidth > 0 ? Math.min(Math.max(centerX, minX), maxX) / this.surfaceWidth : 0.5;
    const y = this.surfaceHeight > 0 ? Math.min(Math.max(centerY, minY), maxY) / this.surfaceHeight : 0.5;
    this.settings.setToolsPosition(x, y);
  }

  private endPan(): void {
    if (this.dragMoved) this.onPersist();
    this.dragMoved = false;
  }

  @Builder
  private button(spec: ToolsButtonSpec) {
    Column() {
      SymbolGlyph(spec.icon).fontSize(20).fontColor(['#FFFFFF'])
    }
    .width(TOOL_BUTTON_VP)
    .height(TOOL_BUTTON_VP)
    .justifyContent(FlexAlign.Center)
    .borderRadius(TOOL_BUTTON_VP / 2)
    .backgroundColor(spec.active ? TOOL_ACTIVE_BG : Color.Transparent)
    .accessibilityText(spec.label)
    .focusable(false)
    .onClick(spec.onTap)
  }

  @Builder
  private ball() {
    Column() {
      SymbolGlyph($r('sys.symbol.chevron_left')).fontSize(20).fontColor(['#FFFFFF'])
    }
    .width(TOOL_BALL_VP)
    .height(TOOL_BALL_VP)
    .justifyContent(FlexAlign.Center)
    .borderRadius(TOOL_BALL_VP / 2)
    .backgroundColor(Color.Black)
    .opacity(0.45)
    .shadow({ radius: 8, color: '#66000000', offsetX: 0, offsetY: 2 })
    .focusable(false)
  }

  @Builder
  private bar() {
    Row({ space: TOOL_GAP_VP }) {
      // The two toggles read their state from properties, so the accent
      // background follows the toggle.
      Column() {
        SymbolGlyph($r('sys.symbol.hand_draw')).fontSize(20).fontColor(['#FFFFFF'])
      }
      .width(TOOL_BUTTON_VP)
      .height(TOOL_BUTTON_VP)
      .justifyContent(FlexAlign.Center)
      .borderRadius(TOOL_BUTTON_VP / 2)
      .backgroundColor(this.touchpadActive ? TOOL_ACTIVE_BG : Color.Transparent)
      .accessibilityText('触控板')
      .focusable(false)
      .onClick(() => this.onToggleTouchpad())
      Column() {
        SymbolGlyph($r('sys.symbol.keyboard')).fontSize(20).fontColor(['#FFFFFF'])
      }
      .width(TOOL_BUTTON_VP)
      .height(TOOL_BUTTON_VP)
      .justifyContent(FlexAlign.Center)
      .borderRadius(TOOL_BUTTON_VP / 2)
      .backgroundColor(this.keyboardOpen ? TOOL_ACTIVE_BG : Color.Transparent)
      .accessibilityText('虚拟键盘')
      .focusable(false)
      .onClick(() => this.onToggleKeyboard())
      this.button({
        icon: $r('sys.symbol.gearshape'),
        label: '设置',
        active: false,
        onTap: () => this.onSettings(),
      })
      this.button({
        icon: $r('sys.symbol.chevron_right'),
        label: '收起',
        active: false,
        onTap: () => this.collapse(),
      })
    }
    .width(this.widthVp())
    .height(TOOL_BAR_HEIGHT_VP)
    .padding({ left: TOOL_PADDING_VP, right: TOOL_PADDING_VP })
    .alignItems(VerticalAlign.Center)
    .justifyContent(FlexAlign.Center)
    .borderRadius(TOOL_BAR_HEIGHT_VP / 2)
    .backgroundColor(Color.Black)
    .opacity(0.55)
    .shadow({ radius: 8, color: '#66000000', offsetX: 0, offsetY: 2 })
    .focusable(false)
  }

  build() {
    Stack() {
      Stack() {
        if (this.settings.toolsCollapsed) {
          this.ball()
        } else {
          this.bar()
        }
      }
      .width(this.widthVp())
      .height(this.heightVp())
      .position({ x: this.leftVp(), y: this.topVp() })
      .hitTestBehavior(HitTestMode.BLOCK_HIERARCHY)
      .focusable(false)
      .onClick(() => this.expand())
      .gesture(
        PanGesture({ distance: 5 })
          .onActionStart(() => this.beginPan())
          .onActionUpdate((ev: GestureEvent) => this.updatePan(ev))
          .onActionEnd(() => this.endPan())
          .onActionCancel(() => this.endPan())
      )
    }
    .width(this.desktopInset ? this.desktopWidthVp : '100%')
    .height(this.desktopInset ? this.desktopHeightVp : '100%')
    .offset({ x: this.desktopOffsetVp })
    .hitTestBehavior(HitTestMode.Transparent)
  }
}
