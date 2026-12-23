import { ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit';
import { deviceInfo } from '@kit.BasicServicesKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { KeyboardAvoidMode, window } from '@kit.ArkUI';
import terminal from 'libohdroid_terminal.so';

// Launch parameters named env.<NAME> become process environment variables
// before the session starts, so renderer diagnostics can be switched on with
// `aa start ... --ps env.VIRGL_LOG_LEVEL debug` without a rebuilt package.
function applyLaunchEnvironment(want: Want): void {
  const parameters: Record<string, Object> = want.parameters ?? {};
  for (const key of Object.keys(parameters)) {
    if (!key.startsWith('env.')) continue;
    const name: string = key.substring(4);
    const raw: Object = parameters[key];
    if (name.length === 0 || raw === undefined || raw === null) continue;
    const value: string = String(raw);
    const result: number = terminal.setenv(name, value);
    hilog.info(0x0000, 'Ohdroid', 'launch env %{public}s=%{public}s result=%{public}d', name, value, result);
  }
}

export default class EntryAbility extends UIAbility {
  onCreate(want: Want): void {
    applyLaunchEnvironment(want);
    // The product is dark throughout; the system bars and the dialogs follow
    // the application's color mode instead of the device's light default.
    this.context.getApplicationContext().setColorMode(ConfigurationConstant.ColorMode.COLOR_MODE_DARK);
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    windowStage.loadContent('pages/Index', (error) => {
      if (error.code) {
        hilog.error(0x0000, 'Ohdroid', 'Cannot open the boot console: %{public}d', error.code);
        return;
      }
      try {
        const mainWindow = windowStage.getMainWindowSync();
        mainWindow.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE);
        mainWindow.setWindowSystemBarProperties({
          statusBarColor: '#080A0C',
          statusBarContentColor: '#F2F5F7',
          navigationBarColor: '#080A0C',
          navigationBarContentColor: '#F2F5F7',
        }).catch((err: Error) => {
          hilog.warn(0x0000, 'Ohdroid', 'Cannot color the system bars: %{public}s', JSON.stringify(err));
        });
        // The guest boot and its display must not be interrupted by the
        // system screen timeout.
        mainWindow.setWindowKeepScreenOn(true).catch((err: Error) => {
          hilog.warn(0x0000, 'Ohdroid', 'Cannot keep the screen on: %{public}s', JSON.stringify(err));
        });
        if (deviceInfo.deviceType === deviceInfo.DeviceTypes.TYPE_2IN1) {
          mainWindow.setWindowDecorHeight(48);
          mainWindow.setWindowDecorVisible(true);
          return;
        }
        try {
          mainWindow.setWindowTitleButtonVisible(false, false, false);
        } catch (err) {
          hilog.warn(0x0000, 'Ohdroid', 'Cannot hide title buttons: %{public}s', JSON.stringify(err));
        }
        try {
          mainWindow.setWindowDecorVisible(false);
        } catch (err) {
          hilog.warn(0x0000, 'Ohdroid', 'Cannot hide window decor: %{public}s', JSON.stringify(err));
        }
      } catch (err) {
        hilog.warn(0x0000, 'Ohdroid', 'Cannot apply window options: %{public}s', JSON.stringify(err));
      }
    });
  }
}
