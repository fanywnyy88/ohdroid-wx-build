// The boot splash: logo, spinner and the title on black. It stays up until
// the guest reports its desktop on screen, so the user never sees the X root
// window in between.
@Component
export struct BootSplash {
  build() {
    Column({ space: 18 }) {
      Image($r('app.media.ulix_icon')).width(96).height(96).borderRadius(20)
      LoadingProgress().width(40).height(40).color('#FFFFFF')
      Text('正在启动Linux桌面').fontSize(17).fontColor('#FFFFFF').textAlign(TextAlign.Center)
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.Center)
    .backgroundColor('#000000')
    .hitTestBehavior(HitTestMode.None)
    .transition(TransitionEffect.OPACITY.animation({ duration: 300, curve: Curve.EaseOut }))
  }
}
