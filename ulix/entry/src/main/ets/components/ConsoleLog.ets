// The guest console log, mirrored from the session's serial console. The
// export button writes the visible transcript through the document picker.
import { common } from '@kit.AbilityKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';

function padTwo(value: number): string {
  return value < 10 ? '0' + value : String(value);
}

function logStamp(at: Date): string {
  return at.getFullYear().toString() + padTwo(at.getMonth() + 1) + padTwo(at.getDate()) + '-' +
    padTwo(at.getHours()) + padTwo(at.getMinutes()) + padTwo(at.getSeconds());
}

@Component
export struct ConsoleLog {
  @Prop text: string;
  onClose: () => void = () => {};
  @State private exporting: boolean = false;

  private async exportLog(): Promise<void> {
    if (this.exporting) {
      return;
    }
    this.exporting = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const options = new picker.DocumentSaveOptions();
      options.newFileNames = ['ulix-log-' + logStamp(new Date()) + '.txt'];
      const uris = await new picker.DocumentViewPicker(context).save(options);
      if (uris.length === 0) {
        return;
      }
      const body = 'Ulix 诊断日志 ' + new Date().toISOString() + '\n\n' + this.text;
      const file = fileIo.openSync(uris[0],
        fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
      try {
        fileIo.writeSync(file.fd, body);
        fileIo.fsyncSync(file.fd);
      } finally {
        fileIo.closeSync(file);
      }
      this.getUIContext().getPromptAction().showToast({ message: '日志已导出' });
    } catch (error) {
      hilog.error(0x0000, 'Ulix', 'log export failed: %{public}s', JSON.stringify(error));
      this.getUIContext().getPromptAction().showToast({ message: '导出失败' });
    } finally {
      this.exporting = false;
    }
  }

  build() {
    Column({ space: 12 }) {
      Row() {
        Text('诊断日志').fontSize(16).fontColor('#FFFFFF').fontWeight(FontWeight.Medium)
        Blank()
        Button('导出', { buttonStyle: ButtonStyleMode.TEXTUAL, controlSize: ControlSize.SMALL })
          .fontColor('#FFFFFF')
          .enabled(!this.exporting)
          .onClick(() => { this.exportLog(); })
        Button('关闭', { buttonStyle: ButtonStyleMode.TEXTUAL, controlSize: ControlSize.SMALL })
          .fontColor('#FFFFFF')
          .onClick(() => this.onClose())
      }
      .width('100%')
      Scroll() {
        Text(this.text.length > 0 ? this.text : '尚无输出')
          .fontSize(12)
          .fontColor('#D0FFFFFF')
          .fontFamily('monospace')
          .width('100%')
          .textAlign(TextAlign.Start)
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.TopStart)
      .scrollBar(BarState.Auto)
      Text('Ulix · Debian Xfce on User Mode Linux')
        .fontSize(12)
        .fontColor('#66FFFFFF')
        .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 16, bottom: 24 })
    .backgroundColor('#F2000000')
    .hitTestBehavior(HitTestMode.Default)
  }
}
