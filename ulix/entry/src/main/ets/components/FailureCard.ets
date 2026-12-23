// The recovery card shown when the Linux session or the desktop cannot run:
// what failed, and retry or the guest console log.
@Component
export struct FailureCard {
  @Prop title: string;
  @Prop detail: string;
  onRetry: () => void = () => {};
  onLog: () => void = () => {};

  build() {
    Column() {
      Column({ space: 16 }) {
        Text(this.title).fontSize(24).fontColor('#202124').width('100%')
        Text(this.detail).fontSize(14).fontColor('#5F6368').width('100%')
        Row({ space: 12 }) {
          Button('重试').layoutWeight(1).onClick(() => this.onRetry())
          Button('查看日志', { buttonStyle: ButtonStyleMode.NORMAL }).layoutWeight(1)
            .onClick(() => this.onLog())
        }
        .width('100%')
      }
      .alignItems(HorizontalAlign.Start)
      .padding(24)
      .width('90%')
      .constraintSize({ maxWidth: 560 })
      .backgroundColor('#FFFFFF')
      .borderRadius(24)
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.Center)
    .backgroundColor('#CC000000')
    .hitTestBehavior(HitTestMode.Default)
  }
}
