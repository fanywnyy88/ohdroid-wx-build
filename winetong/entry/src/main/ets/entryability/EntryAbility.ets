// AbilityConstant serves the guarded spike block in onCreate; Want carries
// the start parameters that onCreate reads.
import { UIAbility, AbilityConstant, Want } from '@kit.AbilityKit';
// hilog reports the environment a start parameter plants in onCreate.
import { hilog } from '@kit.PerformanceAnalysisKit';
import { window } from '@kit.ArkUI';
// spikeEnv plants a worker environment variable before any session starts.
import session from 'libwinetong_session.so';
import { applyKeepScreenOn, loadSettings } from '../service/SettingsStore';
import { applyStoredTheme } from '../service/ThemeService';

export default class EntryAbility extends UIAbility {
  // SPIKE(dynamic-resolution): a stock device cannot inject environment
  // variables into an app process, so the ability start parameter
  // spike_scanout ("WIDTHxHEIGHT@SECONDS") plants the worker's
  // UML_OHOS_SCANOUT_SPIKE here, before any session starts. Batch B replaces
  // this with its own size-request channel.
  //
  // The start parameter force_no_lse2 ("1") plants UML_X86_FORCE_NO_LSE2 the
  // same way: the x86 engine then takes the path of a host without FEAT_LSE2
  // (the split lock for every locked operand that is not naturally aligned),
  // so a device that has the feature can verify that path.
  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    const spike = want.parameters?.spike_scanout;
    if (typeof spike === 'string' && spike.length > 0) {
      hilog.info(0, 'WineTong', 'SPIKE scanout env %{public}s', spike);
      session.spikeEnv('UML_OHOS_SCANOUT_SPIKE', spike);
    }
    const forceNoLse2 = want.parameters?.force_no_lse2;
    if (typeof forceNoLse2 === 'string' && forceNoLse2 === '1') {
      hilog.warn(0, 'WineTong', 'UML_X86_FORCE_NO_LSE2 planted by the start parameter');
      session.spikeEnv('UML_X86_FORCE_NO_LSE2', '1');
    }
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    // Persisted display settings apply once the content is loaded —
    // setColorMode needs the content up, and the keep-screen-on flag targets
    // the app's single window (the launcher and the desktop share it).
    windowStage.loadContent('pages/Index', () => {
      const settings = loadSettings(this.context);
      // The stored theme pair (follow system / pinned light / pinned dark)
      // is applied on every launch, so a pinned look holds across restarts
      // (the settings page applies it live; this covers the next start).
      // That the qualifier set is already resolved for the very first frame
      // is a device-verification item, not a verified claim.
      applyStoredTheme(this.context, settings);
      if (settings.keepScreenOn) {
        applyKeepScreenOn(this.context, settings.keepScreenOn);
      }
    });
  }
}
