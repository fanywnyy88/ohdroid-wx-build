// SPDX-License-Identifier: GPL-2.0-or-later
// The virtual machine editors and the settings available during a session.
import { promptAction } from '@kit.ArkUI';
import { pasteboard } from '@kit.BasicServicesKit';
import { ResolutionChoice, SessionModel } from '../model/SessionModel';
import {
  ProductCard, RowDivider, SectionLabel, SmallButton, StepperRow, Theme, ValueRow,
} from './ProductUI';
import { GuestOperationStatus } from './GuestFilesSheet';

export enum SettingsDestination {
  None,
  ProcessorMemory,
  InterfaceSize,
  Storage,
  Session,
  GuestFiles,
  About,
  Snapshots,
}

@Component
export struct SettingsSheet {
  @ObjectLink model: SessionModel;
  panel: SettingsDestination = SettingsDestination.Session;
  // The values this sheet edits, held here so each press shows its result at
  // once: writes made inside SessionModel's methods do not reach the sheet's
  // @ObjectLink, so the sheet reads and writes these copies instead.
  @State private vcpus: number = 8;
  @State private memoryGiB: number = 6;
  @State private dataGiB: number = 8;
  @State private pendingScale: number = 0;
  onChanged: () => void = () => {};
  onDone: () => void = () => {};
  onConsole: () => void = () => {};
  onGuestFiles: () => void = () => {};
  onStop: () => void = () => {};
  onErase: () => void = () => {};
  onAbout: () => void = () => {};

  aboutToAppear(): void {
    this.vcpus = this.model.vcpus;
    this.memoryGiB = this.model.memoryGiB;
    this.dataGiB = this.model.dataGiB;
    this.pendingScale = this.model.currentResolution()?.scale ?? this.model.displayScale;
  }

  build() {
    Column() {
      Row() {
        Text(this.panelTitle())
          .fontSize(20)
          .fontWeight(FontWeight.Medium)
          .fontColor(Theme.text)
        Blank()
        SmallButton({ label: this.panel === SettingsDestination.InterfaceSize ||
          this.panel === SettingsDestination.Storage ? '取消' : '完成', onTap: this.onDone })
      }
      .width('100%')
      .height(48)
      .alignItems(VerticalAlign.Center)

      if (this.panel === SettingsDestination.Session) {
        GuestOperationStatus({ tools: this.model.guestTools })
      }

      Scroll() {
        Column({ space: 18 }) {
          if (this.panel === SettingsDestination.Session) {
            this.sessionSettings()
          } else if (this.panel === SettingsDestination.ProcessorMemory) {
            this.processorMemoryEditor()
          } else if (this.panel === SettingsDestination.InterfaceSize) {
            this.interfaceSizeEditor()
          } else if (this.panel === SettingsDestination.Storage) {
            this.storageEditor()
          }
        }
        .width('100%')
        .alignItems(HorizontalAlign.Start)
        .padding({ top: 8, bottom: 28 })
      }
      .layoutWeight(1)
      .width('100%')
      .scrollBar(BarState.Off)
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 4 })
  }

  private panelTitle(): string {
    switch (this.panel) {
      case SettingsDestination.ProcessorMemory: return '处理器与内存';
      case SettingsDestination.InterfaceSize: return '界面大小';
      case SettingsDestination.Storage: return '调整存储大小';
      default: return '设置';
    }
  }

  @Builder
  processorMemoryEditor() {
    ProductCard() {
      StepperRow({
        label: '处理器',
        value: this.vcpus,
        unit: 'vCPU',
        minimum: 1,
        maximum: 16,
        onStep: (delta: number) => {
          this.model.setVcpus(this.vcpus + delta);
          this.vcpus = this.model.vcpus;
          this.onChanged();
        },
      })
      RowDivider()
      StepperRow({
        label: '内存',
        value: this.memoryGiB,
        unit: 'GiB',
        minimum: 2,
        maximum: 8,
        onStep: (delta: number) => {
          this.model.setMemoryGiB(this.memoryGiB + delta);
          this.memoryGiB = this.model.memoryGiB;
          this.onChanged();
        },
      })
      Text('处理器与内存在下次启动生效。')
        .fontSize(12)
        .fontColor(Theme.secondary)
        .margin({ top: 8 })
    }
  }

  @Builder
  interfaceSizeEditor() {
    ProductCard() {
      ForEach(this.model.resolutionChoices().slice().reverse(), (choice: ResolutionChoice) => {
        Row({ space: 12 }) {
          Radio({ value: `${choice.scale}`, group: 'interface-size' })
            .checked(Math.abs(choice.scale - this.pendingScale) < 1e-6)
            .radioStyle({ checkedBackgroundColor: Theme.accent, indicatorColor: Theme.onAccent })
            .accessibilityText(`${choice.dpi} DPI · ${this.choiceCaption(choice)}`)
            .onChange((selected: boolean) => {
              if (selected) this.pendingScale = choice.scale;
            })
          Column({ space: 2 }) {
            Text(`${choice.dpi} DPI`)
              .fontSize(15)
              .fontColor(Theme.text)
            Text(this.choiceCaption(choice))
              .fontSize(12)
              .fontColor(Theme.secondary)
          }
          .alignItems(HorizontalAlign.Start)
          .layoutWeight(1)
          .accessibilityLevel('no-hide-descendants')
        }
        .width('100%')
        .padding({ top: 10, bottom: 10 })
        .onClick(() => {
          this.pendingScale = choice.scale;
        })
      }, (choice: ResolutionChoice) => `${choice.scale}`)
    }
    Text('DPI 越低，界面元素越小，同屏可显示更多内容。下次启动 Android 时生效。')
      .fontSize(12)
      .fontColor(Theme.secondary)
    Row() {
      Blank()
      SmallButton({ label: '保存', onTap: () => this.saveResolution() })
    }
    .width('100%')
  }

  @Builder
  storageEditor() {
    ProductCard() {
      Text(`${this.dataGiB} GiB`)
        .fontSize(32)
        .fontWeight(FontWeight.Medium)
        .fontColor(Theme.text)
      Text(this.model.storageSummary())
        .fontSize(14)
        .fontColor(Theme.secondary)
        .margin({ top: 6 })

      Slider({ value: this.dataGiB, min: 4, max: 128, step: 4 })
        .slideRange({ from: Math.max(4, this.model.dataCapacityGiB), to: 128 })
        .selectedColor(Theme.accent)
        .trackColor(Theme.raised)
        .blockColor(Theme.accent)
        .width('100%')
        .margin({ top: 12 })
        .onChange((value: number) => {
          this.dataGiB = Math.max(value, this.model.dataCapacityGiB);
        })

      Text(this.storageChangeDescription())
        .fontSize(13)
        .fontColor(Theme.secondary)
    }
    Row() {
      Blank()
      SmallButton({
        label: '保存',
        available: this.dataGiB !== this.model.dataGiB,
        onTap: () => {
          this.model.setDataGiB(this.dataGiB);
          this.onChanged();
          this.onDone();
        },
      })
    }
    .width('100%')
  }

  private storageChangeDescription(): string {
    if (this.model.dataCapacityGiB === 0) return `首次启动将创建 ${this.dataGiB} GiB 的数据盘。`;
    if (this.dataGiB > this.model.dataCapacityGiB) return `下次启动扩容至 ${this.dataGiB} GiB。`;
    if (this.model.dataGiB > this.model.dataCapacityGiB) return '保存后将取消待执行的扩容。';
    return '数据盘只能增大，扩容在下次启动时生效。';
  }

  @Builder
  sessionSettings() {
    SectionLabel({ label: '应用' })
    ProductCard() {
      ValueRow({
        title: '安装 APK',
        detail: '选择 APK 并安装到 Android',
        chevron: true,
        available: !this.model.guestTools.working,
        onTap: () => { this.model.guestTools.installApk(); },
      })
      RowDivider()
      ValueRow({
        title: '清除访问密码',
        detail: '下次进入时重新设置访问密码',
        chevron: true,
        onTap: () => {
          this.model.setAccessPassword('');
          promptAction.showToast({ message: '访问密码已清除' });
        },
      })
    }

    SectionLabel({ label: '文件' })
    ProductCard() {
      ValueRow({ title: '内部存储', detail: '浏览、上传和保存 Android 文件', chevron: true,
        onTap: this.onGuestFiles })
    }

    SectionLabel({ label: '统计' })
    ProductCard() {
      Row({ space: 12 }) {
        Column({ space: 2 }) {
          Text('统计')
            .fontSize(Theme.rowTitleSize)
            .fontColor(Theme.text)
          Text('在会话上方显示 Whdroid 的 CPU 用量、Android 内存与帧率')
            .fontSize(Theme.rowDetailSize)
            .fontColor(Theme.secondary)
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)
        Toggle({ type: ToggleType.Switch, isOn: this.model.statsOn })
          .selectedColor(Theme.accent)
          .onChange((on: boolean) => {
            this.model.setStats(on);
          })
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)

      if (this.model.statsOn) {
        Text(this.model.statsText())
          .fontSize(12)
          .fontColor(Theme.secondary)
          .margin({ top: 8 })
      }
    }

    SectionLabel({ label: '开发者' })
    this.developerSection()

    SectionLabel({ label: '诊断' })
    this.diagnosticsSection()

    SectionLabel({ label: '操作' })
    ProductCard() {
      ValueRow({ title: '日志', detail: '查看内核与 Android 输出', chevron: true, onTap: this.onConsole })
      RowDivider()
      ValueRow({ title: '关于 Whdroid', chevron: true, onTap: this.onAbout })
      RowDivider()
      ValueRow({
        title: '停止 Android',
        danger: true,
        onTap: this.onStop,
      })
      RowDivider()
      ValueRow({
        title: '擦除虚拟设备',
        detail: '删除系统盘与数据盘，下次启动重新初始化',
        danger: true,
        onTap: this.onErase,
      })
    }
  }

  private adbCommand(): string {
    const address = this.model.adbAddress.length > 0 ? this.model.adbAddress : '127.0.0.1';
    return `adb connect ${address}:5555`;
  }

  private copyAdbCommand(): void {
    const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, this.adbCommand());
    pasteboard.getSystemPasteboard().setData(data).then(() => {
      this.model.adbNote = '已复制连接命令';
    }).catch((err: Error) => {
      this.model.adbNote = `复制失败：${err.message}`;
    });
  }

  @Builder
  developerSection() {
    ProductCard() {
      Row({ space: 12 }) {
        Column({ space: 2 }) {
          Text('ADB over network')
            .fontSize(Theme.rowTitleSize)
            .fontColor(Theme.text)
          Text(this.model.adbOn ? '已开启，按电脑的 adb 连接' : '让同一网络中的电脑连接 Android')
            .fontSize(Theme.rowDetailSize)
            .fontColor(Theme.secondary)
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        Toggle({ type: ToggleType.Switch, isOn: this.model.adbOn })
          .selectedColor(Theme.accent)
          .enabled(!this.model.adbBusy)
          .onChange((on: boolean) => {
            this.model.setAdbOverNetwork(on);
          })
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)

      if (this.model.adbOn) {
        Row({ space: 8 }) {
          Text(this.adbCommand())
            .fontSize(13)
            .fontColor(Theme.text)
            .fontFamily('monospace')
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
            .layoutWeight(1)
          SmallButton({ label: '复制', onTap: () => this.copyAdbCommand() })
        }
        .width('100%')
        .margin({ top: 10 })
        .alignItems(VerticalAlign.Center)
      }
      if (this.model.adbNote.length > 0) {
        Text(this.model.adbNote)
          .fontSize(12)
          .fontColor(Theme.secondary)
          .margin({ top: 8 })
      }
      Text('开启后，同一网络中的电脑无需在 Android 上确认即可连接；用完请关闭。')
        .fontSize(12)
        .fontColor(Theme.secondary)
        .margin({ top: 8 })
    }
  }

  @Builder
  diagnosticsSection() {
    ProductCard() {
      ValueRow({
        title: '创建错误报告',
        detail: '先由 Android 生成报告，再选择保存位置',
        chevron: true,
        available: !this.model.guestTools.working,
        onTap: () => { this.model.guestTools.createReport(); },
      })
      if (this.model.guestTools.reportName.length > 0) {
        RowDivider()
        ValueRow({
          title: '导出错误报告',
          detail: this.model.guestTools.reportName,
          chevron: true,
          available: !this.model.guestTools.working,
          onTap: () => { this.model.guestTools.exportReport(); },
        })
      }
    }
  }

  private choiceCaption(choice: ResolutionChoice): string {
    const scale = `${Math.round(choice.scale * 100)}%`;
    if (choice.isNative) return `${scale} · 设备密度`;
    if (choice.scale === 1 && this.model.resolutionChoices().length > 1) return `${scale} · 界面较小`;
    return scale;
  }

  private saveResolution(): void {
    this.model.setDisplayScale(this.pendingScale);
    this.onChanged();
    this.onDone();
  }
}
