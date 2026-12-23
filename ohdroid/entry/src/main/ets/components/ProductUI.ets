// SPDX-License-Identifier: GPL-2.0-or-later
// The product's visual pieces: one palette, flat cards, one-step rows and the
// small status marks Andarium's screens use. Everything is a plain system
// font on a dark surface; the boot screen dims the guest display instead of
// covering it.
export class Theme {
  static readonly background: string = '#080A0C';
  static readonly surface: string = '#0F1317';
  static readonly raised: string = '#151B21';
  static readonly border: string = '#1E262D';
  static readonly text: string = '#F2F5F7';
  static readonly secondary: string = '#7E8B96';
  static readonly accent: string = '#8DDFBA';
  static readonly onAccent: string = '#06110C';
  static readonly error: string = '#FF8A80';
  static readonly radiusCard: number = 22;
  static readonly radiusButton: number = 12;
  static readonly pagePadding: number = 20;
  static readonly rowTitleSize: number = 16;
  static readonly rowDetailSize: number = 13;
}

@Component
export struct PageTitle {
  title: string = '';
  subtitle: string = '';
  action: string = '';
  onAction: () => void = () => {};

  build() {
    Row() {
      Column({ space: 3 }) {
        Text(this.title).fontSize(28).fontWeight(FontWeight.Bold).fontColor(Theme.text)
        if (this.subtitle.length > 0) {
          Text(this.subtitle).fontSize(12).fontColor(Theme.secondary)
        }
      }
      .alignItems(HorizontalAlign.Start)
      .layoutWeight(1)

      if (this.action.length > 0) {
        Button(this.action)
          .type(ButtonType.Normal)
          .height(32)
          .padding({ left: 12, right: 12 })
          .fontSize(13)
          .fontColor(Theme.text)
          .backgroundColor(Theme.raised)
          .borderRadius(16)
          .onClick(() => this.onAction())
      }
    }
    .width('100%')
    .alignItems(VerticalAlign.Center)
  }
}

@Component
export struct ProductCard {
  @BuilderParam content: () => void;

  build() {
    Column() {
      this.content()
    }
    .width('100%')
    .padding(16)
    .backgroundColor(Theme.surface)
    .borderRadius(Theme.radiusCard)
    .border({ width: 1, color: Theme.border })
    .alignItems(HorizontalAlign.Start)
  }
}

@Component
export struct SectionLabel {
  label: string = '';

  build() {
    Text(this.label)
      .fontSize(13)
      .fontWeight(FontWeight.Medium)
      .letterSpacing(0.5)
      .fontColor(Theme.secondary)
      .margin({ left: 4, bottom: 8 })
  }
}

@Component
export struct ValueRow {
  title: string = '';
  // @Prop so a row whose text changes when its screen rebuilds is redrawn;
  // a plain member keeps the value it was created with.
  @Prop detail: string = '';
  @Prop value: string = '';
  chevron: boolean = false;
  danger: boolean = false;
  // A row of the virtual machine has its action at the end as a capsule, as
  // Andarium's rows do: Edit, Change, Resize. @Prop like `detail`, since a
  // row can change its label in place while an action runs.
  @Prop buttonLabel: string = '';
  @Prop available: boolean = true;
  onButton: () => void = () => {};
  onTap: () => void = () => {};

  build() {
    Row({ space: 8 }) {
      Column({ space: 2 }) {
        Text(this.title)
          .fontSize(Theme.rowTitleSize)
          .fontColor(this.danger ? Theme.error : Theme.text)
        if (this.detail.length > 0) {
          Text(this.detail).fontSize(Theme.rowDetailSize).fontColor(Theme.secondary)
        }
      }
      .alignItems(HorizontalAlign.Start)
      .layoutWeight(1)

      if (this.buttonLabel.length > 0) {
        Button(this.buttonLabel)
          .type(ButtonType.Normal)
          .height(34)
          .padding({ left: 16, right: 16 })
          .fontSize(14)
          .fontWeight(FontWeight.Medium)
          .fontColor(Theme.accent)
          .backgroundColor('#228DDFBA')
          .borderRadius(17)
          .onClick(() => this.onButton())
      } else {
        if (this.value.length > 0) {
          Text(this.value).fontSize(14).fontColor(Theme.secondary)
        }
        if (this.chevron) {
          Text('›').fontSize(20).fontColor(Theme.secondary)
        }
      }
    }
    .width('100%')
    .enabled(this.available)
    .opacity(this.available ? 1 : 0.55)
    .onClick(() => {
      // With a capsule the capsule is the row's one action, as on Andarium.
      if (this.buttonLabel.length === 0) this.onTap();
    })
  }
}

// Rows keep no vertical padding of their own: the card's padding is the
// margin above the first row and below the last one, and the divider between
// two rows carries the space between them. A row that brings its own
// breathing room (CapabilitySwitch has a minimum height) asks for a flush
// divider so the card does not grow.
@Component
export struct RowDivider {
  spaced: boolean = true;

  build() {
    if (this.spaced) {
      Divider().color(Theme.border).strokeWidth(1).margin({ top: 14, bottom: 14 })
    } else {
      Divider().color(Theme.border).strokeWidth(1)
    }
  }
}

// One choice of a segmented picker. The selection is a @Prop, so a changed
// choice redraws through the component rather than a builder parameter
// captured when the row was built.
@Component
export struct SegmentOption {
  label: string = '';
  @Prop selected: boolean = false;
  onPick: () => void = () => {};

  build() {
    Text(this.label)
      .fontSize(14)
      .fontColor(this.selected ? Theme.onAccent : Theme.text)
      .backgroundColor(this.selected ? Theme.accent : Theme.raised)
      .padding({ left: 14, right: 14, top: 8, bottom: 8 })
      .borderRadius(10)
      .onClick(() => this.onPick())
  }
}

// A numeric setting with a stepper. The value is a @Prop, so the number and
// the buttons' enabled state follow the parent's own state.
@Component
export struct StepperRow {
  label: string = '';
  @Prop value: number = 0;
  unit: string = '';
  @Prop minimum: number = 0;
  @Prop maximum: number = 100;
  onStep: (delta: number) => void = () => {};

  build() {
    Row({ space: 8 }) {
      Text(this.label)
        .fontSize(16)
        .fontColor(Theme.text)
        .layoutWeight(1)
      SmallButton({
        label: '−',
        available: this.value > this.minimum,
        onTap: () => this.onStep(-1),
      })
      Text(`${this.value} ${this.unit}`)
        .fontSize(15)
        .fontColor(Theme.text)
        .width(72)
        .textAlign(TextAlign.Center)
      SmallButton({
        label: '+',
        available: this.value < this.maximum,
        onTap: () => this.onStep(1),
      })
    }
    .width('100%')
    .alignItems(VerticalAlign.Center)
  }
}

// Three choices in a row. Written out rather than through ForEach: an item
// whose key does not change keeps the selection it was built with.
@Component
export struct SegmentedRow {
  labels: string[] = [];
  @Prop selected: number = 0;
  onPick: (index: number) => void = () => {};

  build() {
    Row({ space: 8 }) {
      SegmentOption({
        label: this.labels[0],
        selected: this.selected === 0,
        onPick: () => this.onPick(0),
      })
      SegmentOption({
        label: this.labels[1],
        selected: this.selected === 1,
        onPick: () => this.onPick(1),
      })
      SegmentOption({
        label: this.labels[2],
        selected: this.selected === 2,
        onPick: () => this.onPick(2),
      })
    }
  }
}

@Component
export struct StepRowView {
  title: string = '';
  @Prop detail: string = '';
  // 0 pending, 1 active, 2 done.
  @Prop state: number = 0;

  build() {
    Row({ space: 12 }) {
      Stack({ alignContent: Alignment.Center }) {
        if (this.state === 2) {
          SymbolGlyph($r('sys.symbol.checkmark_circle_fill'))
            .fontSize(22)
            .fontColor([Theme.accent])
        } else if (this.state === 1) {
          LoadingProgress()
            .width(22)
            .height(22)
            .color(Theme.accent)
        } else {
          SymbolGlyph($r('sys.symbol.circle'))
            .fontSize(22)
            .fontColor([Theme.secondary])
        }
      }
      .width(24)
      .height(24)

      Column({ space: 2 }) {
        Text(this.title)
          .fontSize(16)
          .fontColor(this.state === 0 ? Theme.secondary : Theme.text)
          .fontWeight(this.state === 1 ? FontWeight.Medium : FontWeight.Normal)
        if (this.detail.length > 0) {
          Text(this.detail)
            .fontSize(13)
            .fontColor(this.state === 1 ? Theme.accent : Theme.secondary)
        }
      }
      .alignItems(HorizontalAlign.Start)
      .layoutWeight(1)
    }
    .width('100%')
    .alignItems(VerticalAlign.Top)
  }
}

@Component
export struct PulseDot {
  @State private dim: boolean = false;

  aboutToAppear(): void {
    animateTo({
      duration: 900,
      curve: Curve.EaseInOut,
      iterations: -1,
      playMode: PlayMode.Alternate,
    }, () => {
      this.dim = true;
    });
  }

  build() {
    Circle({ width: 8, height: 8 })
      .fill(Theme.accent)
      .opacity(this.dim ? 0.35 : 1)
  }
}

@Component
export struct StatusPill {
  label: string = '';
  color: string = Theme.secondary;

  build() {
    Text(this.label)
      .fontSize(12)
      .fontColor(this.color === Theme.accent ? Theme.onAccent : Theme.text)
      .backgroundColor(this.color)
      .padding({ left: 10, right: 10, top: 4, bottom: 4 })
      .borderRadius(10)
  }
}

@Component
export struct ProductButton {
  label: string = '';
  primary: boolean = true;
  available: boolean = true;
  onTap: () => void = () => {};

  build() {
    Button(this.label)
      .type(ButtonType.Normal)
      .width('100%')
      .height(48)
      .fontSize(16)
      .fontWeight(FontWeight.Medium)
      .fontColor(this.primary ? Theme.onAccent : Theme.text)
      .backgroundColor(this.primary ? Theme.accent : Theme.raised)
      .borderRadius(Theme.radiusButton)
      .enabled(this.available)
      .opacity(this.available ? 1 : 0.4)
      .onClick(() => this.onTap())
  }
}

@Component
export struct SmallButton {
  label: string = '';
  destructive: boolean = false;
  @Prop available: boolean = true;
  onTap: () => void = () => {};

  build() {
    Button(this.label)
      .type(ButtonType.Normal)
      .height(36)
      .padding({ left: 14, right: 14 })
      .fontSize(14)
      .fontColor(this.destructive ? Theme.onAccent : Theme.text)
      .backgroundColor(this.destructive ? Theme.error : Theme.raised)
      .borderRadius(10)
      .enabled(this.available)
      .opacity(this.available ? 1 : 0.4)
      .onClick(() => this.onTap())
  }
}

// A card above the virtual machine for something to know before starting, as
// Andarium's Home notices: a title, a sentence or two, and a way to close it
// when the notice is not about a condition that passes by itself.
@Component
export struct NoticeCard {
  title: string = '';
  @Prop text: string = '';
  showClose: boolean = false;
  onClose: () => void = () => {};

  build() {
    Row({ space: 12 }) {
      Column({ space: 3 }) {
        Text(this.title)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor(Theme.text)
        Text(this.text)
          .fontSize(13)
          .fontColor(Theme.secondary)
      }
      .alignItems(HorizontalAlign.Start)
      .layoutWeight(1)
      if (this.showClose) {
        SmallButton({ label: '关闭', onTap: this.onClose })
      }
    }
    .width('100%')
    .padding(16)
    .backgroundColor(Theme.raised)
    .borderRadius(Theme.radiusCard)
    .border({ width: 1, color: Theme.border })
    .alignItems(VerticalAlign.Center)
  }
}
