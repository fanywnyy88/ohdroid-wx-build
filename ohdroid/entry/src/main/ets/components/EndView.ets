// SPDX-License-Identifier: GPL-2.0-or-later
// What a run left: a stop the person asked for reads differently from one
// the guest chose, and a failure carries the report to copy. A fresh start
// stays available here, unlike Andarium's fresh-process requirement.
import { promptAction } from '@kit.ArkUI';
import pasteboard from '@ohos.pasteboard';
import { EndKind, SessionModel } from '../model/SessionModel';
import { ProductButton, SmallButton, Theme } from './ProductUI';

@Component
export struct EndView {
  @ObjectLink model: SessionModel;
  onRestart: () => void = () => {};
  onConsole: () => void = () => {};
  onHome: () => void = () => {};

  build() {
    Column() {
      Scroll() {
        Row() {
          Column({ space: 16 }) {
            Stack({ alignContent: Alignment.Center }) {
              Circle({ width: 96, height: 96 })
                .fill(Color.Transparent)
                .border({ width: 2, color: this.markColor() })
              Text('A')
                .fontSize(40)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.markColor())
            }
            .width(96)
            .height(96)
            .margin({ top: 24 })

            Text(this.headline())
              .fontSize(24)
              .fontWeight(FontWeight.Bold)
              .fontColor(Theme.text)
              .textAlign(TextAlign.Center)
              .width('100%')

            Text(this.advice())
              .fontSize(15)
              .fontColor(Theme.secondary)
              .textAlign(TextAlign.Center)
              .width('100%')

            Text(this.model.reportText())
              .fontSize(12)
              .fontFamily('monospace')
              .fontColor(Theme.secondary)
              .width('100%')
              .padding(14)
              .backgroundColor(Theme.raised)
              .borderRadius(16)
              .textAlign(TextAlign.Start)

            Row({ space: 10 }) {
              SmallButton({ label: '复制报告', onTap: () => this.copyReport() })
              SmallButton({ label: '查看日志', onTap: this.onConsole })
            }
            .width('100%')
            .justifyContent(FlexAlign.Center)

            ProductButton({ label: '启动 Android', primary: true, onTap: this.onRestart })

            SmallButton({ label: '返回首页', onTap: this.onHome })
          }
          .width('100%')
          .constraintSize({ maxWidth: 520 })
        }
        .width('100%')
        .justifyContent(FlexAlign.Center)
        .padding({ left: 24, right: 24, top: 20, bottom: 24 })
      }
      .width('100%')
      .height('100%')
      .scrollBar(BarState.Off)
    }
    .width('100%')
    .height('100%')
    .backgroundColor(Theme.background)
  }

  private headline(): string {
    if (this.model.endKind === EndKind.Restart) return 'Android 正在重启';
    if (this.model.endKind === EndKind.Failed) return 'Android 意外停止';
    if (this.model.endKind === EndKind.ShutDown) return 'Android 已关机';
    return '已停止 Android';
  }

  private markColor(): string {
    return this.model.endKind === EndKind.Failed ? Theme.error : Theme.accent;
  }

  private advice(): string {
    if (this.model.endKind === EndKind.Restart) return '正在重新启动 Android…';
    if (this.model.endKind === EndKind.ShutDown) return '可以启动 Android，或返回首页管理数据盘和快照。';
    if (this.model.endKind === EndKind.StoppedByUser) return '再次启动 Android 即可继续使用。';
    const error = Math.abs(this.model.workerError);
    if (error === 12) return '本机未能分配所选内存。请返回首页，调小虚拟设备的内存后再启动。';
    if (error === 28) return '本机存储空间不足。请释放空间后重试。';
    return '可以重新启动 Android。如果再次失败，请查看日志或复制报告。';
  }

  private copyReport(): void {
    try {
      const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, this.model.reportText());
      pasteboard.getSystemPasteboard().setDataSync(data);
      promptAction.showToast({ message: '报告已复制' });
    } catch (err) {
      promptAction.showToast({ message: '复制失败' });
    }
  }
}
