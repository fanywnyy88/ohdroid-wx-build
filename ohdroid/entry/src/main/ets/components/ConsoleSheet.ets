// SPDX-License-Identifier: GPL-2.0-or-later
// The guest console, opened from the boot screen or the session settings.
// The model writes into the sheet only while it is visible, so the running
// session does not re-render the page for every console chunk.
import { promptAction } from '@kit.ArkUI';
import pasteboard from '@ohos.pasteboard';
import { SessionModel } from '../model/SessionModel';
import { SmallButton, Theme } from './ProductUI';

@Component
export struct ConsoleSheet {
  @ObjectLink model: SessionModel;
  onDone: () => void = () => {};
  private scroller: Scroller = new Scroller();
  private timer: number = -1;

  aboutToAppear(): void {
    setTimeout(() => {
      this.toBottom();
    }, 50);
    this.timer = setInterval(() => {
      this.toBottom();
    }, 500);
  }

  aboutToDisappear(): void {
    if (this.timer >= 0) clearInterval(this.timer);
    this.timer = -1;
  }

  build() {
    Column() {
      Row({ space: 8 }) {
        Text('日志')
          .fontSize(20)
          .fontWeight(FontWeight.Medium)
          .fontColor(Theme.text)
        Blank()
        SmallButton({ label: '复制', onTap: () => this.copyLog() })
        SmallButton({ label: '清空', onTap: () => this.model.clearConsole() })
        SmallButton({ label: '完成', onTap: this.onDone })
      }
      .width('100%')
      .height(48)
      .alignItems(VerticalAlign.Center)

      Scroll(this.scroller) {
        Text(this.model.consoleText.length > 0 ? this.model.consoleText : '等待内核输出…')
          .fontSize(12)
          .fontFamily('monospace')
          .fontColor('#B6C2CC')
          .width('100%')
          .textAlign(TextAlign.Start)
      }
      .layoutWeight(1)
      .width('100%')
      .padding(12)
      .backgroundColor(Theme.surface)
      .borderRadius(12)
      .border({ width: 1, color: Theme.border })
      .scrollBar(BarState.Auto)
      .align(Alignment.TopStart)
    }
    .width('100%')
    .height('100%')
    .padding({ left: 16, right: 16, top: 8, bottom: 16 })
    .backgroundColor(Theme.background)
  }

  private toBottom(): void {
    try {
      this.scroller.scrollEdge(Edge.Bottom);
    } catch (err) {
      // The scroller is not laid out yet during the first append.
    }
  }

  private copyLog(): void {
    try {
      const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, this.model.consoleText);
      pasteboard.getSystemPasteboard().setDataSync(data);
      promptAction.showToast({ message: '日志已复制' });
    } catch (err) {
      promptAction.showToast({ message: '复制失败' });
    }
  }
}
