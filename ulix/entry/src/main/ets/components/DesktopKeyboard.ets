// Virtual keyboard for the Debian Xfce desktop. Keys are sent as OHOS key
// codes through the same session input channel as a physical keyboard.
//
// The rows are staggered like a hardware QWERTY keyboard and the keys are
// deliberately large: the previous uniform grid put every row on the same
// left edge, which made touch typing error-prone on a tablet.
import { KeyCode } from '@kit.InputKit';

interface KeyDef {
  label: string;
  code: number;
  weight: number;
  shiftLabel?: string;
}

interface KeyRow {
  indent: number;
  keys: KeyDef[];
}

enum Modifier { Shift, Ctrl, Alt }

// ArkUI refreshes a @Builder's UI only when it receives a single object
// literal by reference. The modifier stays at its first value with several
// value parameters, so the active background must travel in this object.
interface ModifierDef {
  label: string;
  widthVp: number;
  active: boolean;
  modifier: Modifier;
}

const KEY_HEIGHT: number = 42;
const KEY_GAP: number = 5;
const KEY_RADIUS: number = 8;
const KEY_FONT: number = 16;
const LABEL_FONT: number = 12;

const KEY_BG: string = '#18FFFFFF';
const ACTIVE_BG: string = '#B3355F97';
const KEY_BORDER: string = '#4DFFFFFF';
const PANEL_BG: string = '#80181A1E';
const LABEL_SHADOW: ShadowOptions = { radius: 2, color: '#E6000000', offsetX: 0, offsetY: 1 };

const FN_ROW: KeyRow = {
  indent: 0,
  keys: [
    { label: 'Esc', code: KeyCode.KEYCODE_ESCAPE, weight: 1.2 },
    { label: 'F1', code: KeyCode.KEYCODE_F1, weight: 1 },
    { label: 'F2', code: KeyCode.KEYCODE_F2, weight: 1 },
    { label: 'F3', code: KeyCode.KEYCODE_F3, weight: 1 },
    { label: 'F4', code: KeyCode.KEYCODE_F4, weight: 1 },
    { label: 'F5', code: KeyCode.KEYCODE_F5, weight: 1 },
    { label: 'F6', code: KeyCode.KEYCODE_F6, weight: 1 },
    { label: 'F7', code: KeyCode.KEYCODE_F7, weight: 1 },
    { label: 'F8', code: KeyCode.KEYCODE_F8, weight: 1 },
    { label: 'F9', code: KeyCode.KEYCODE_F9, weight: 1 },
    { label: 'F10', code: KeyCode.KEYCODE_F10, weight: 1 },
    { label: 'F11', code: KeyCode.KEYCODE_F11, weight: 1 },
    { label: 'F12', code: KeyCode.KEYCODE_F12, weight: 1 },
  ],
};

const DIGIT_ROW: KeyRow = {
  indent: 0,
  keys: [
    { label: '`', code: KeyCode.KEYCODE_GRAVE, weight: 0.9, shiftLabel: '~' },
    { label: '1', code: KeyCode.KEYCODE_1, weight: 1, shiftLabel: '!' },
    { label: '2', code: KeyCode.KEYCODE_2, weight: 1, shiftLabel: '@' },
    { label: '3', code: KeyCode.KEYCODE_3, weight: 1, shiftLabel: '#' },
    { label: '4', code: KeyCode.KEYCODE_4, weight: 1, shiftLabel: '$' },
    { label: '5', code: KeyCode.KEYCODE_5, weight: 1, shiftLabel: '%' },
    { label: '6', code: KeyCode.KEYCODE_6, weight: 1, shiftLabel: '^' },
    { label: '7', code: KeyCode.KEYCODE_7, weight: 1, shiftLabel: '&' },
    { label: '8', code: KeyCode.KEYCODE_8, weight: 1, shiftLabel: '*' },
    { label: '9', code: KeyCode.KEYCODE_9, weight: 1, shiftLabel: '(' },
    { label: '0', code: KeyCode.KEYCODE_0, weight: 1, shiftLabel: ')' },
    { label: '-', code: KeyCode.KEYCODE_MINUS, weight: 1, shiftLabel: '_' },
    { label: '=', code: KeyCode.KEYCODE_EQUALS, weight: 1, shiftLabel: '+' },
    { label: '⌫', code: KeyCode.KEYCODE_DEL, weight: 2.2 },
  ],
};

const QWERTY_ROW: KeyRow = {
  indent: 0.3,
  keys: [
    { label: 'Tab', code: KeyCode.KEYCODE_TAB, weight: 1.5 },
    { label: 'q', code: KeyCode.KEYCODE_Q, weight: 1 },
    { label: 'w', code: KeyCode.KEYCODE_W, weight: 1 },
    { label: 'e', code: KeyCode.KEYCODE_E, weight: 1 },
    { label: 'r', code: KeyCode.KEYCODE_R, weight: 1 },
    { label: 't', code: KeyCode.KEYCODE_T, weight: 1 },
    { label: 'y', code: KeyCode.KEYCODE_Y, weight: 1 },
    { label: 'u', code: KeyCode.KEYCODE_U, weight: 1 },
    { label: 'i', code: KeyCode.KEYCODE_I, weight: 1 },
    { label: 'o', code: KeyCode.KEYCODE_O, weight: 1 },
    { label: 'p', code: KeyCode.KEYCODE_P, weight: 1 },
    { label: '[', code: KeyCode.KEYCODE_LEFT_BRACKET, weight: 1, shiftLabel: '{' },
    { label: ']', code: KeyCode.KEYCODE_RIGHT_BRACKET, weight: 1, shiftLabel: '}' },
    { label: '\\', code: KeyCode.KEYCODE_BACKSLASH, weight: 1, shiftLabel: '|' },
  ],
};

const HOME_ROW: KeyRow = {
  indent: 0.6,
  keys: [
    { label: 'Caps', code: KeyCode.KEYCODE_CAPS_LOCK, weight: 1.7 },
    { label: 'a', code: KeyCode.KEYCODE_A, weight: 1 },
    { label: 's', code: KeyCode.KEYCODE_S, weight: 1 },
    { label: 'd', code: KeyCode.KEYCODE_D, weight: 1 },
    { label: 'f', code: KeyCode.KEYCODE_F, weight: 1 },
    { label: 'g', code: KeyCode.KEYCODE_G, weight: 1 },
    { label: 'h', code: KeyCode.KEYCODE_H, weight: 1 },
    { label: 'j', code: KeyCode.KEYCODE_J, weight: 1 },
    { label: 'k', code: KeyCode.KEYCODE_K, weight: 1 },
    { label: 'l', code: KeyCode.KEYCODE_L, weight: 1 },
    { label: ';', code: KeyCode.KEYCODE_SEMICOLON, weight: 1, shiftLabel: ':' },
    { label: '\'', code: KeyCode.KEYCODE_APOSTROPHE, weight: 1, shiftLabel: '"' },
    { label: 'Enter', code: KeyCode.KEYCODE_ENTER, weight: 1.8 },
  ],
};

const ZXCV_KEYS: KeyDef[] = [
  { label: 'z', code: KeyCode.KEYCODE_Z, weight: 1 },
  { label: 'x', code: KeyCode.KEYCODE_X, weight: 1 },
  { label: 'c', code: KeyCode.KEYCODE_C, weight: 1 },
  { label: 'v', code: KeyCode.KEYCODE_V, weight: 1 },
  { label: 'b', code: KeyCode.KEYCODE_B, weight: 1 },
  { label: 'n', code: KeyCode.KEYCODE_N, weight: 1 },
  { label: 'm', code: KeyCode.KEYCODE_M, weight: 1 },
  { label: ',', code: KeyCode.KEYCODE_COMMA, weight: 1, shiftLabel: '<' },
  { label: '.', code: KeyCode.KEYCODE_PERIOD, weight: 1, shiftLabel: '>' },
  { label: '/', code: KeyCode.KEYCODE_SLASH, weight: 1, shiftLabel: '?' },
];

const SPACE_KEY: KeyDef = { label: '空格', code: KeyCode.KEYCODE_SPACE, weight: 5.5 };
const LEFT_KEY: KeyDef = { label: '←', code: KeyCode.KEYCODE_DPAD_LEFT, weight: 1 };
const UP_KEY: KeyDef = { label: '↑', code: KeyCode.KEYCODE_DPAD_UP, weight: 1 };
const DOWN_KEY: KeyDef = { label: '↓', code: KeyCode.KEYCODE_DPAD_DOWN, weight: 1 };
const RIGHT_KEY: KeyDef = { label: '→', code: KeyCode.KEYCODE_DPAD_RIGHT, weight: 1 };

@Component
export struct DesktopKeyboard {
  onKey: (code: number, down: boolean) => void = () => {};
  onClose: () => void = () => {};

  @State private shift: boolean = false;
  @State private ctrl: boolean = false;
  @State private alt: boolean = false;
  @State private fn: boolean = false;
  @State private pressed: number = 0;
  // Measured panel width in vp. Every row uses one common key unit; the
  // widest row (the home row) determines the unit so no row compresses its
  // keys. Defaults to a typical tablet width until onAreaChange reports.
  @State private panelWidthVp: number = 900;

  // Inner width is the panel minus its 8 vp side paddings. Each row consumes
  // indent + key weights in units and KEY_GAP per child boundary; take the
  // smallest unit that fits the widest row, so all keys keep one size.
  private keyUnitVp(): number {
    const inner = Math.max(240, this.panelWidthVp - 16);
    let unit = (inner - KEY_GAP * 13) / 15.1;
    unit = Math.min(unit, (inner - KEY_GAP * 14) / 14.8);
    unit = Math.min(unit, (inner - KEY_GAP * 13) / 14.3);
    unit = Math.min(unit, (inner - KEY_GAP * 12) / 14.7);
    unit = Math.min(unit, (inner - KEY_GAP * 12) / 13.2);
    unit = Math.min(unit, (inner - KEY_GAP * 7) / 13.4);
    return Math.max(20, unit);
  }

  aboutToDisappear(): void {
    if (this.pressed !== 0) {
      this.onKey(this.pressed, false);
      this.pressed = 0;
    }
    if (this.shift) this.onKey(KeyCode.KEYCODE_SHIFT_LEFT, false);
    if (this.ctrl) this.onKey(KeyCode.KEYCODE_CTRL_LEFT, false);
    if (this.alt) this.onKey(KeyCode.KEYCODE_ALT_LEFT, false);
  }

  private keyLabel(def: KeyDef): string {
    if (this.shift) {
      if (def.shiftLabel !== undefined) return def.shiftLabel;
      if (def.label.length === 1) {
        const code = def.label.charCodeAt(0);
        if (code >= 97 && code <= 122) return def.label.toUpperCase();
      }
    }
    return def.label;
  }

  private pressKey(def: KeyDef, event: TouchEvent): void {
    if (event.type === TouchType.Down) {
      this.onKey(def.code, true);
      this.pressed = def.code;
    } else if (event.type === TouchType.Up || event.type === TouchType.Cancel) {
      this.onKey(def.code, false);
      if (this.pressed === def.code) this.pressed = 0;
      if (this.shift) {
        this.shift = false;
        this.onKey(KeyCode.KEYCODE_SHIFT_LEFT, false);
      }
    }
  }

  private toggle(modifier: Modifier): void {
    switch (modifier) {
      case Modifier.Shift:
        this.shift = !this.shift;
        this.onKey(KeyCode.KEYCODE_SHIFT_LEFT, this.shift);
        break;
      case Modifier.Ctrl:
        this.ctrl = !this.ctrl;
        this.onKey(KeyCode.KEYCODE_CTRL_LEFT, this.ctrl);
        break;
      case Modifier.Alt:
        this.alt = !this.alt;
        this.onKey(KeyCode.KEYCODE_ALT_LEFT, this.alt);
        break;
    }
  }

  @Builder
  private keyButton(def: KeyDef) {
    Text(this.keyLabel(def))
      .fontSize(this.keyLabel(def).length > 2 ? LABEL_FONT : KEY_FONT)
      .fontColor(Color.White)
      .textShadow(LABEL_SHADOW)
      .textAlign(TextAlign.Center)
      .height(KEY_HEIGHT)
      .width(def.weight * this.keyUnitVp())
      .backgroundColor(this.pressed === def.code ? ACTIVE_BG : KEY_BG)
      .borderRadius(KEY_RADIUS)
      .border({ width: 1, color: KEY_BORDER })
      .focusable(false)
      .onTouch((event: TouchEvent) => this.pressKey(def, event))
  }

  @Builder
  private modifierKey(def: ModifierDef) {
    Text(def.label)
      .fontSize(LABEL_FONT)
      .fontColor(Color.White)
      .textShadow(LABEL_SHADOW)
      .textAlign(TextAlign.Center)
      .height(KEY_HEIGHT)
      .width(def.widthVp)
      .backgroundColor(def.active ? ACTIVE_BG : KEY_BG)
      .borderRadius(KEY_RADIUS)
      .border({ width: 1, color: KEY_BORDER })
      .focusable(false)
      .onClick(() => this.toggle(def.modifier))
  }

  @Builder
  private keyRow(row: KeyRow) {
    Row({ space: KEY_GAP }) {
      if (row.indent > 0) {
        Row().width(row.indent * this.keyUnitVp()).height(KEY_HEIGHT)
      }
      ForEach(row.keys, (def: KeyDef) => {
        this.keyButton(def);
      }, (def: KeyDef) => def.code.toString())
    }
    .width('100%')
  }

  build() {
    Column({ space: KEY_GAP }) {
      Row({ space: 8 }) {
        Text('键盘').fontSize(13).fontColor('#CCFFFFFF').textShadow(LABEL_SHADOW)
        Blank()
        Text(this.fn ? '字母' : 'F1-F12')
          .fontSize(12)
          .fontColor('#CCFFFFFF')
          .textShadow(LABEL_SHADOW)
          .padding({ left: 8, right: 8, top: 4, bottom: 4 })
          .borderRadius(6)
          .backgroundColor(this.fn ? ACTIVE_BG : KEY_BG)
          .focusable(false)
          .onClick(() => { this.fn = !this.fn; })
        Text('收起')
          .fontSize(13)
          .fontColor('#CCFFFFFF')
          .textShadow(LABEL_SHADOW)
          .padding({ left: 8, right: 8, top: 4, bottom: 4 })
          .focusable(false)
          .onClick(() => this.onClose())
      }
      .width('100%')
      .padding({ left: 4, right: 4 })
      this.keyRow(this.fn ? FN_ROW : DIGIT_ROW)
      this.keyRow(QWERTY_ROW)
      this.keyRow(HOME_ROW)
      Row({ space: KEY_GAP }) {
        Row().width(0.9 * this.keyUnitVp()).height(KEY_HEIGHT)
        this.modifierKey({ label: 'Shift', widthVp: 1.9 * this.keyUnitVp(), active: this.shift,
          modifier: Modifier.Shift })
        ForEach(ZXCV_KEYS, (def: KeyDef) => {
          this.keyButton(def);
        }, (def: KeyDef) => def.code.toString())
        this.modifierKey({ label: 'Shift', widthVp: 1.9 * this.keyUnitVp(), active: this.shift,
          modifier: Modifier.Shift })
      }
      .width('100%')
      Row({ space: KEY_GAP }) {
        Row().width(1.2 * this.keyUnitVp()).height(KEY_HEIGHT)
        this.modifierKey({ label: 'Ctrl', widthVp: 1.5 * this.keyUnitVp(), active: this.ctrl,
          modifier: Modifier.Ctrl })
        this.modifierKey({ label: 'Alt', widthVp: 1.2 * this.keyUnitVp(), active: this.alt,
          modifier: Modifier.Alt })
        this.keyButton(SPACE_KEY)
        this.keyButton(LEFT_KEY)
        this.keyButton(UP_KEY)
        this.keyButton(DOWN_KEY)
        this.keyButton(RIGHT_KEY)
      }
      .width('100%')
    }
    .width('100%')
    .constraintSize({ maxWidth: 1000 })
    .padding({ left: 8, right: 8, top: 8, bottom: 14 })
    .backgroundColor(PANEL_BG)
    .borderRadius({ topLeft: 16, topRight: 16 })
    .hitTestBehavior(HitTestMode.BLOCK_HIERARCHY)
    .onAreaChange((_old: Area, now: Area) => {
      const width = Number(now.width);
      if (width > 0 && width !== this.panelWidthVp) this.panelWidthVp = width;
    })
  }
}
