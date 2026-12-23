// Shared start card for the content tabs while the session is idle: a fresh
// launch with no guest image waits here for the user's explicit start. The
// card mirrors the pages' empty-state shape so the library, running and files
// tabs read the same before the first start.
import { common } from '@kit.AbilityKit';
import { SessionController } from '../service/SessionController';

@Component
export struct EngineStartCard {
  @Consume session: SessionController;

  private hostContext(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  build() {
    Column({ space: 12 }) {
      SymbolGlyph($r('sys.symbol.play_circle'))
        .fontSize(46)
        .fontColor([$r('app.color.accent')])
      Text($r('app.string.engine_start_title'))
        .fontSize(17)
        .fontWeight(FontWeight.Medium)
        .fontColor($r('app.color.text_primary'))
      Text($r('app.string.engine_start_desc'))
        .fontSize(13)
        .fontColor($r('app.color.text_secondary'))
        .textAlign(TextAlign.Center)
        .constraintSize({ maxWidth: 360 })
      Button($r('app.string.engine_start_action'), { type: ButtonType.Normal })
        .height(42)
        .padding({ left: 22, right: 22 })
        .borderRadius(9)
        .backgroundColor($r('app.color.action_primary'))
        .fontColor($r('app.color.action_text'))
        .accessibilityText($r('app.string.engine_start_action'))
        .onClick(() => {
          this.session.startIfNeeded(this.hostContext());
        })
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.Center)
    .padding(24)
  }
}
