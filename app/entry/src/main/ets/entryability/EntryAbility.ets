import { AbilityConstant, UIAbility, Want } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { window } from '@kit.ArkUI';
import native from 'libentry.so';

const DOMAIN: number = 0x0000;
const TAG: string = 'UMLMinimal';
const ALPINE_DISK: string = 'uml-alpine.img.gz';

export default class EntryAbility extends UIAbility {
  private stage?: window.WindowStage;

  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    hilog.info(DOMAIN, TAG, 'onCreate');
    this.handleShellRequest(want);
  }

  onNewWant(want: Want): void {
    this.handleShellRequest(want);
  }

  private handleShellRequest(want: Want): void {
    const mode: string | undefined = want.parameters?.['umlShell'] as string | undefined;
    if (mode === 'alpine') {
      const resources = this.context.resourceManager;
      try {
        const seed = resources.getRawFdSync(ALPINE_DISK);
        try {
          const result = native.startAlpineShell(this.context.cacheDir, this.context.filesDir,
            seed.fd, seed.offset, seed.length);
          hilog.info(DOMAIN, 'UMLShell', 'start_result=%{public}d', result);
        } finally {
          resources.closeRawFdSync(ALPINE_DISK);
        }
      } catch (err) {
        hilog.error(DOMAIN, 'UMLShell', 'cannot open Alpine disk %{public}s', JSON.stringify(err));
      }
    }
    const input: string | undefined = want.parameters?.['umlInput'] as string | undefined;
    if (typeof input === 'string') {
      const result: number = native.sendShellInput(input + '\n');
      hilog.info(DOMAIN, 'UMLShell', 'input_result=%{public}d', result);
    }
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    this.stage = windowStage;
    this.loadPage();
  }

  onWindowStageDestroy(): void {
    this.stage = undefined;
  }

  private loadPage(): void {
    this.stage?.loadContent('pages/Index', (err) => {
      if (err.code) {
        hilog.error(DOMAIN, TAG, 'loadContent failed: %{public}s', JSON.stringify(err));
        return;
      }
      hilog.info(DOMAIN, TAG, 'loadContent ok');
    });
  }
}
