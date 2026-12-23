import { UIAbility } from '@kit.AbilityKit';
import { deviceInfo } from '@kit.BasicServicesKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { KeyboardAvoidMode, window } from '@kit.ArkUI';

export default class EntryAbility extends UIAbility {
  onWindowStageCreate(windowStage: window.WindowStage): void {
    windowStage.loadContent('pages/Index', (error) => {
      if (error.code) {
        hilog.error(0x0000, 'Ulix', 'Cannot open workspace: %{public}d', error.code);
        return;
      }
      try {
        const mainWindow = windowStage.getMainWindowSync();
        mainWindow.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE);
        // The desktop is the product; an unattended first install must not be
        // interrupted by the system screen timeout.
        mainWindow.setWindowKeepScreenOn(true).catch((err: Error) => {
          hilog.warn(0x0000, 'Ulix', 'Cannot keep the screen on: %{public}s', JSON.stringify(err));
        });
        if (deviceInfo.deviceType === deviceInfo.DeviceTypes.TYPE_2IN1) {
          mainWindow.setWindowDecorHeight(48);
          mainWindow.setWindowDecorVisible(true);
          return;
        }
        try {
          mainWindow.setWindowTitleButtonVisible(false, false, false);
        } catch (err) {
          hilog.warn(0x0000, 'Ulix', 'Cannot hide title buttons: %{public}s', JSON.stringify(err));
        }
        try {
          mainWindow.setWindowDecorVisible(false);
        } catch (err) {
          hilog.warn(0x0000, 'Ulix', 'Cannot hide window decor: %{public}s', JSON.stringify(err));
        }
        // The desktop owns the whole screen; system bars are not part of the
        // session output.
        mainWindow.setWindowLayoutFullScreen(true)
          .then(() => mainWindow.setSpecificSystemBarEnabled('status', false))
          .then(() => mainWindow.setSpecificSystemBarEnabled('navigation', false))
          // The gesture indicator in the bottom center is a bar of its own;
          // hiding 'navigation' leaves it over the guest.
          .then(() => mainWindow.setSpecificSystemBarEnabled('navigationIndicator', false))
          .catch((err: Error) => {
            hilog.warn(0x0000, 'Ulix', 'Cannot enter immersive layout: %{public}s', JSON.stringify(err));
          });
      } catch (err) {
        hilog.warn(0x0000, 'Ulix', 'Cannot apply window options: %{public}s', JSON.stringify(err));
      }
    });
  }
}
