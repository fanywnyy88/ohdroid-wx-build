import native from 'libentry.so';
import { hilog } from '@kit.PerformanceAnalysisKit';

@Entry
@Component
struct Index {
  @State title: string = 'UML Minimal';
  @State nativeText: string = 'calling native...';
  @State sum: number = 0;

  aboutToAppear(): void {
    this.refresh();
  }

  private refresh(): void {
    this.nativeText = native.hello();
    this.sum = native.add(2, 3);
    hilog.info(0x0000, 'UMLMinimal', 'native hello: %{public}s', this.nativeText);
  }

  build() {
    Column({ space: 16 }) {
      Text(this.title)
        .fontSize(28)
        .fontWeight(FontWeight.Bold)
      Text(this.nativeText)
        .fontSize(16)
        .textAlign(TextAlign.Center)
      Text(`native add(2, 3) = ${this.sum}`)
        .fontSize(18)
      Button('Call native again')
        .onClick(() => {
          this.refresh();
        })
    }
    .width('100%')
    .height('100%')
    .padding(24)
    .justifyContent(FlexAlign.Center)
  }
}
