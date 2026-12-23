// Theme service for WineTong (UI-1a): applies the launcher's theme mode to
// the app color mode so the resource manager resolves $r('app.color.*')
// from the base (light) or the dark qualifier set. The pure decision rules
// live in ThemePlan (host-transpile tested); this module owns the kit call
// and the settings-to-mode wiring. setColorMode takes effect immediately
// and rebuilds the ArkUI tree, which re-resolves every color resource —
// the mechanism that makes the settings page's theme controls visibly
// switch the launcher between the light and the dark sets. Wine draws its
// own desktop and is unaffected either way.
import { common, ConfigurationConstant } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { AppSettings } from './SettingsStore';
import { ThemeMode, modeFromSettings } from './ThemePlan';

const DOMAIN: number = 0;
const TAG: string = 'WineTongTheme';

// Platform color mode for a theme mode. Follow-system restores the
// platform default (the app tracks the system switch); the pinned modes
// fix the qualifier set regardless of the system. Pure.
function colorModeConstant(mode: ThemeMode): ConfigurationConstant.ColorMode {
  if (mode === 'light') {
    return ConfigurationConstant.ColorMode.COLOR_MODE_LIGHT;
  }
  if (mode === 'dark') {
    return ConfigurationConstant.ColorMode.COLOR_MODE_DARK;
  }
  return ConfigurationConstant.ColorMode.COLOR_MODE_NOT_SET;
}

// Theme mode for a loaded settings object.
export function storedThemeMode(settings: AppSettings): ThemeMode {
  return modeFromSettings(settings.followSystemTheme, settings.darkPinned);
}

// Applies a theme mode now (the settings page's controls; the apply is
// immediate and survives as the persisted choice the caller saves).
export function applyThemeMode(context: common.Context, mode: ThemeMode): void {
  try {
    context.getApplicationContext().setColorMode(colorModeConstant(mode));
    hilog.info(DOMAIN, TAG, 'Theme mode applied %{public}s', mode);
  } catch (error) {
    hilog.warn(DOMAIN, TAG, 'Theme mode apply failed: %{public}s', JSON.stringify(error));
  }
}

// Applies the persisted theme choice (the ability's startup path: the
// pinned modes must hold across restarts, not only while the settings page
// is open). Failures are logged and non-fatal.
export function applyStoredTheme(context: common.Context, settings: AppSettings): void {
  applyThemeMode(context, storedThemeMode(settings));
}
