// SPDX-License-Identifier: GPL-2.0-or-later
// The product preferences: processor count, memory, display extent and the
// side keys' idle opacity. Values are read once when the page appears and
// written when the person changes them.
import { common } from '@kit.AbilityKit';
import dataPreferences from '@ohos.data.preferences';
import { hilog } from '@kit.PerformanceAnalysisKit';

const STORE_NAME: string = 'ohdroid_settings';

export class SettingsStore {
  private store: dataPreferences.Preferences | undefined = undefined;

  open(context: common.UIAbilityContext): void {
    try {
      this.store = dataPreferences.getPreferencesSync(context, { name: STORE_NAME });
    } catch (err) {
      this.store = undefined;
      hilog.warn(0x0000, 'Ohdroid', 'cannot open settings: %{public}s', JSON.stringify(err));
    }
  }

  number(key: string, fallback: number): number {
    if (this.store === undefined) return fallback;
    try {
      const value = this.store.getSync(key, fallback);
      return typeof value === 'number' ? value : fallback;
    } catch (err) {
      return fallback;
    }
  }

  flag(key: string, fallback: boolean): boolean {
    if (this.store === undefined) return fallback;
    try {
      const value = this.store.getSync(key, fallback);
      return typeof value === 'boolean' ? value : fallback;
    } catch (err) {
      return fallback;
    }
  }

  text(key: string, fallback: string): string {
    if (this.store === undefined) return fallback;
    try {
      const value = this.store.getSync(key, fallback);
      return typeof value === 'string' ? value : fallback;
    } catch (err) {
      return fallback;
    }
  }

  put(key: string, value: dataPreferences.ValueType): void {
    if (this.store === undefined) return;
    try {
      this.store.putSync(key, value);
      this.store.flushSync();
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot save %{public}s: %{public}s', key, JSON.stringify(err));
    }
  }
}
