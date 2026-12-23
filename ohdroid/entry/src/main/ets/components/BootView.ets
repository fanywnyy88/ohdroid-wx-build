// SPDX-License-Identifier: GPL-2.0-or-later
// The boot screen: the guest's display dimmed behind the status line, the
// four steps the console reports, and the first-start and slow-start notes.
// Android's sys.boot_completed ends this screen, as it does on Andarium; the
// first guest frame only starts showing the guest behind the dim.
import { SessionModel } from '../model/SessionModel';
import {
  ProductCard, PulseDot, RowDivider, SmallButton, StepRowView, Theme,
} from './ProductUI';

@Component
export struct BootView {
  @ObjectLink model: SessionModel;
  onStop: () => void = () => {};
  onConsole: () => void = () => {};

  build() {
    Column() {
      Row({ space: 8 }) {
        PulseDot()
        Text(this.statusText())
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor(Theme.accent)
        Blank()
        Text(this.clock())
          .fontSize(15)
          .fontColor(Theme.secondary)
          .fontFamily('monospace')
      }
      .width('100%')
      .height(48)
      .padding({ left: 24, right: 24 })
      .alignItems(VerticalAlign.Center)

      Scroll() {
        Row() {
          Column({ space: 18 }) {
            Text('Ohdroid')
              .fontSize(30)
              .fontWeight(FontWeight.Bold)
              .fontColor(Theme.text)
              .width('100%')

            if (this.model.slowStart) {
              this.slowCard()
            }

            ProductCard() {
              StepRowView({
                title: '系统镜像',
                detail: this.systemDetail(),
                state: this.stepState(0),
              })
              RowDivider()
              StepRowView({
                title: 'Linux 内核',
                detail: `${this.model.vcpus} vCPU · ${this.model.memoryGiB} GiB RAM`,
                state: this.stepState(1),
              })
              RowDivider()
              StepRowView({
                title: '存储',
                detail: this.model.firstBoot ? `首次使用前准备 ${this.model.dataGiB} GiB` :
                  `系统盘 1.0 GB · 数据盘 ${this.model.dataGiB} GiB`,
                state: this.stepState(2),
              })
              RowDivider()
              StepRowView({
                title: '启动',
                detail: this.model.firstBoot ? '首次设置' : '启动系统服务',
                state: this.stepState(3),
              })
            }

            if (this.model.firstBoot) {
              this.noteCard($r('sys.symbol.wand_and_stars_fill'), '首次启动的设置可能需要几分钟。')
            }
          }
          .width('100%')
          .constraintSize({ maxWidth: 560 })
        }
        .width('100%')
        .justifyContent(FlexAlign.Center)
        .padding({ left: 20, right: 20, top: 8, bottom: 24 })
      }
      .layoutWeight(1)
      .width('100%')
      .scrollBar(BarState.Off)
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#A6080A0C')
  }

  private statusText(): string {
    if (this.model.stopping) return '正在停止…';
    return '正在启动 Android';
  }

  private stepState(index: number): number {
    if (this.model.bootStage > index) return 2;
    if (this.model.bootStage === index) return 1;
    return 0;
  }

  private systemDetail(): string {
    if (this.model.bootStage > 0) return 'LineageOS 24 · 只读';
    if (this.model.provision >= 1) return 'LineageOS 24 · 只读';
    if (this.model.provision < 0) return '准备中';
    return `准备中 · ${Math.round(this.model.provision * 100)}%`;
  }

  private clock(): string {
    const minutes = Math.floor(this.model.elapsed / 60);
    const seconds = this.model.elapsed % 60;
    return `${minutes.toString().padStart(2, '0')}:${seconds.toString().padStart(2, '0')}`;
  }

  @Builder
  noteCard(symbol: Resource, text: string) {
    ProductCard() {
      Row({ space: 10 }) {
        SymbolGlyph(symbol)
          .fontSize(18)
          .fontColor([Theme.accent])
        Text(text)
          .fontSize(13)
          .fontColor(Theme.secondary)
          .layoutWeight(1)
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)
    }
  }

  @Builder
  slowCard() {
    ProductCard() {
      Row({ space: 8 }) {
        SymbolGlyph($r('sys.symbol.hourglass'))
          .fontSize(18)
          .fontColor([Theme.accent])
        Text(this.model.firstBoot ? '启动时间比预期长' : '启动时间比平时长')
          .fontSize(16)
          .fontWeight(FontWeight.Medium)
          .fontColor(Theme.text)
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)

      Text('可以继续等待，也可以停止。')
        .fontSize(13)
        .fontColor(Theme.secondary)
        .margin({ top: 4 })
      Text(`${this.stepTitle(this.model.bootStage)} · ${this.clock()}`)
        .fontSize(13)
        .fontWeight(FontWeight.Medium)
        .fontColor(Theme.accent)
        .margin({ top: 8 })
      Row({ space: 10 }) {
        SmallButton({ label: '停止', destructive: true, onTap: this.onStop })
        SmallButton({ label: '查看日志', onTap: this.onConsole })
      }
      .margin({ top: 12 })
    }
  }

  private stepTitle(index: number): string {
    if (index <= 0) return '系统镜像';
    if (index === 1) return 'Linux 内核';
    if (index === 2) return '存储';
    return '启动';
  }
}
