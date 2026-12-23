import { UIAbility } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';

export default class EntryAbility extends UIAbility {
  onCreate(): void {
    AppStorage.setOrCreate('hongyunGuestLogging', this.context.applicationInfo.debug);
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    stage.loadContent('pages/Index', (error) => {
      if (error.code !== 0) {
        hilog.error(0, 'Hongyun', '打开客体控制台失败，错误码 %{public}d', error.code);
      }
    });
  }
}
