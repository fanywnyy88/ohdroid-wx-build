// The settings panel: input, display, virtual machine and network. Sliders
// write the shared settings object; the page persists them and applies the
// ones that need a desktop restart.
import {
  DesktopSettings,
  DPI_SCALE_MAX,
  DPI_SCALE_MIN,
  DPI_SCALE_STEP,
  effectiveDpi,
  MAX_CPUS,
  MAX_MEMORY_GIB,
} from '../service/DesktopSettings';

@Component
export struct SettingsPanel {
  @ObjectLink settings: DesktopSettings;
  // The device baseline before the user scale; the effective DPI follows it.
  @Prop baselineDpi: number;
  @Prop ruleCount: number;
  onClose: () => void = () => {};
  onForwards: () => void = () => {};
  onRestart: () => void = () => {};
  onReset: () => void = () => {};
  onLog: () => void = () => {};
  onPersist: () => void = () => {};

  private confirmReset(): void {
    AlertDialog.show({
      title: $r('app.string.reset_disk_title'),
      message: $r('app.string.reset_disk_message'),
      primaryButton: {
        value: $r('app.string.reset_disk_action'),
        action: () => this.onReset(),
      },
      secondaryButton: {
        value: $r('app.string.cancel'),
        action: () => {},
      },
    });
  }

  build() {
    Column() {
      Scroll() {
        Column({ space: 14 }) {
          Row() {
            Text('设置').fontSize(20).fontWeight(FontWeight.Medium).fontColor('#202124')
            Blank()
            Button('关闭', { buttonStyle: ButtonStyleMode.TEXTUAL, controlSize: ControlSize.SMALL })
              .onClick(() => this.onClose())
          }
          .width('100%')
          Text('输入与显示').fontSize(13).fontColor('#5F6368').width('100%')
          Column({ space: 8 }) {
            Row({ space: 8 }) {
              Column({ space: 2 }) {
                Text($r('app.string.settings_auto_show_ime')).fontSize(16).fontColor('#202124')
                Text($r('app.string.settings_auto_show_ime_desc')).fontSize(12).fontColor('#5F6368')
              }
              .alignItems(HorizontalAlign.Start)
              .layoutWeight(1)
              Toggle({ type: ToggleType.Switch, isOn: this.settings.autoShowIme })
                .selectedColor('#FF7DB8FF')
                .accessibilityText($r('app.string.settings_auto_show_ime'))
                .onChange((isOn: boolean) => {
                  this.settings.autoShowIme = isOn;
                  this.onPersist();
                })
            }
            .width('100%')
            Divider().color('#E0E0E0').width('100%')
            Row() {
              Text('触控板速度').fontSize(16).fontColor('#202124')
              Blank()
              Text(this.settings.touchpadSpeed.toFixed(1) + '×').fontSize(14).fontColor('#5F6368')
            }
            .width('100%')
            Slider({ value: this.settings.touchpadSpeed, min: 0.5, max: 2.0, step: 0.1 })
              .width('100%')
              .accessibilityText('触控板速度')
              .onChange((value: number, mode: SliderChangeMode) => {
                this.settings.setTouchpadSpeed(value);
                if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) this.onPersist();
              })
            Divider().color('#E0E0E0').width('100%')
            Row() {
              Text('桌面缩放').fontSize(16).fontColor('#202124')
              Blank()
              Text(this.settings.dpiScale.toFixed(2) + '×').fontSize(14).fontColor('#5F6368')
            }
            .width('100%')
            Slider({ value: this.settings.dpiScale, min: DPI_SCALE_MIN, max: DPI_SCALE_MAX, step: DPI_SCALE_STEP })
              .width('100%')
              .accessibilityText('桌面缩放')
              .onChange((value: number, mode: SliderChangeMode) => {
                this.settings.setDpiScale(value);
                if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) this.onPersist();
              })
            Text('有效 DPI ' + effectiveDpi(this.baselineDpi, this.settings.dpiScale) + ' · 重启桌面后生效')
              .fontSize(12).fontColor('#5F6368').width('100%')
            Divider().color('#E0E0E0').width('100%')
            Row() {
              Column({ space: 2 }) {
                Text('强制全屏').fontSize(16).fontColor('#202124')
                Text('全屏时忽略屏幕圆角，桌面铺满整个屏幕').fontSize(12).fontColor('#5F6368')
              }
              .alignItems(HorizontalAlign.Start)
              .layoutWeight(1)
              Toggle({ type: ToggleType.Switch, isOn: this.settings.forceFullscreen })
                .selectedColor('#FF7DB8FF')
                .onChange((isOn: boolean) => {
                  this.settings.forceFullscreen = isOn;
                  this.onPersist();
                })
            }
            .width('100%')
            Text('重启桌面后生效').fontSize(12).fontColor('#5F6368').width('100%')
          }
          .width('100%')
          .padding(16)
          .backgroundColor('#F5F5F5')
          .borderRadius(16)
          Text('虚拟机').fontSize(13).fontColor('#5F6368').width('100%')
          Column({ space: 8 }) {
            Row() {
              Text('处理器核心').fontSize(16).fontColor('#202124')
              Blank()
              Text(this.settings.cpuCount + ' 核').fontSize(14).fontColor('#5F6368')
            }
            .width('100%')
            Slider({ value: this.settings.cpuCount, min: 1, max: MAX_CPUS, step: 1 })
              .width('100%')
              .accessibilityText('处理器核心')
              .onChange((value: number, mode: SliderChangeMode) => {
                this.settings.setCpuCount(value);
                if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) this.onPersist();
              })
            Divider().color('#E0E0E0').width('100%')
            Row() {
              Text('内存').fontSize(16).fontColor('#202124')
              Blank()
              Text(this.settings.memoryGiB + ' GiB').fontSize(14).fontColor('#5F6368')
            }
            .width('100%')
            Slider({ value: this.settings.memoryGiB, min: 1, max: MAX_MEMORY_GIB, step: 1 })
              .width('100%')
              .accessibilityText('内存')
              .onChange((value: number, mode: SliderChangeMode) => {
                this.settings.setMemoryGiB(value);
                if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) this.onPersist();
              })
            Text('重启桌面后生效').fontSize(12).fontColor('#5F6368').width('100%')
          }
          .width('100%')
          .padding(16)
          .backgroundColor('#F5F5F5')
          .borderRadius(16)
          Text($r('app.string.reset_disk_section')).fontSize(13).fontColor('#5F6368').width('100%')
          Column({ space: 8 }) {
            Button($r('app.string.reset_disk_action'), { type: ButtonType.Normal })
              .width('100%')
              .height(42)
              .borderRadius(9)
              .fontSize(14)
              .backgroundColor('#FFFCE8E6')
              .fontColor('#FFC5221F')
              .onClick(() => this.confirmReset())
            Text($r('app.string.reset_disk_description'))
              .fontSize(12).fontColor('#5F6368').width('100%')
          }
          .width('100%')
          .padding(16)
          .backgroundColor('#F5F5F5')
          .borderRadius(16)
          Text('网络').fontSize(13).fontColor('#5F6368').width('100%')
          Button({ type: ButtonType.Normal }) {
            Row({ space: 8 }) {
              Column({ space: 2 }) {
                Text('端口映射').fontSize(16).fontColor('#202124')
                Text(this.ruleCount + ' 条规则 · 下次启动生效').fontSize(12).fontColor('#5F6368')
              }
              .alignItems(HorizontalAlign.Start)
              .layoutWeight(1)
              SymbolGlyph($r('sys.symbol.chevron_right')).fontSize(16).fontColor(['#9AA0A6'])
            }
            .width('100%')
            .padding({ left: 16, right: 16 })
          }
          .buttonStyle(ButtonStyleMode.TEXTUAL)
          .width('100%')
          .height(64)
          .backgroundColor('#F5F5F5')
          .borderRadius(16)
          .onClick(() => this.onForwards())
          Text('关于').fontSize(13).fontColor('#5F6368').width('100%')
          Column({ space: 6 }) {
            Text($r('app.string.about_message')).fontSize(13).fontColor('#202124').width('100%')
            Text($r('app.string.open_source_notice')).fontSize(12).fontColor('#5F6368').width('100%')
          }
          .width('100%')
          .padding(16)
          .backgroundColor('#F5F5F5')
          .borderRadius(16)
          Row({ space: 12 }) {
            Button('重启桌面')
              .layoutWeight(1)
              .onClick(() => this.onRestart())
            Button('诊断日志', { buttonStyle: ButtonStyleMode.NORMAL })
              .layoutWeight(1)
              .onClick(() => this.onLog())
          }
          .width('100%')
        }
        .width('92%')
        .constraintSize({ maxWidth: 560 })
        .padding(20)
        .backgroundColor('#FFFFFF')
        .borderRadius(20)
        .margin({ top: 20, bottom: 20 })
      }
      .width('100%')
      .height('100%')
      .align(Alignment.Center)
      .scrollBar(BarState.Auto)
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#CC000000')
    .hitTestBehavior(HitTestMode.Default)
  }
}
