// App settings persistence for WineTong: the launcher-side display settings
// (keep screen on, follow system theme, the pinned light/dark appearance)
// plus the desktop input and boot choices. The store is the single source:
// the desktop and the settings page both write load-modify-save against this
// one file and touch disjoint fields, so a desktop toggle and a settings
// change never clobber each other. The download URI stays in the separate
// preferences store owned by the session controller — the design keeps
// drive-grant data apart from these UI settings. Same discipline as
// AppLibraryStore: schemaVersioned JSON, tolerant field-level load, atomic
// temp-file write.
import { common } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { adoptDarkPinned } from './ThemePlan';
import { DEFAULT_TOUCHPAD_SPEED, normalizeTouchpadSpeed } from './TouchpadPlan';

export const WINDOWS_SCALE_OPTIONS: number[] = [100, 125, 150, 175, 200, 225, 250, 300, 350, 400];
export const DEFAULT_WINDOWS_SCALE: number = 200;
// vCPUs offered to the guest. The kernel reserves UML_OHOS_MAX_CPUS slots
// (16); the UI caps the choice at the common host core count so the carriers
// do not oversubscribe the device.
export const CPU_COUNT_OPTIONS: number[] = [1, 2, 3, 4, 5, 6, 7, 8];
export const DEFAULT_CPU_COUNT: number = 4;
// Guest RAM choices. The runtime accepts any MiB-aligned size that fits its
// address envelope; the product offers the round capacities.
export const MEMORY_MIB_OPTIONS: number[] = [512, 1024, 2048, 3072, 4096];
export const DEFAULT_MEMORY_MIB: number = 4096;

// Direct3D backend used when a program has no per-program override. The
// numbers match the launch protocol and library settings: 0 media default, 1
// WineD3D OpenGL, 2 WineD3D Vulkan, 3 DXVK Vulkan. Auto prefers DXVK when
// the running media reports it, and otherwise leaves the choice to the media.
export const DX_ENGINE_AUTO: number = 0;
export const DX_ENGINE_WINED3D_GL: number = 1;
export const DX_ENGINE_WINED3D_VK: number = 2;
export const DX_ENGINE_DXVK: number = 3;
export const DEFAULT_DX_ENGINE: number = DX_ENGINE_AUTO;

export function normalizeCpuCount(count: number): number {
  return CPU_COUNT_OPTIONS.includes(count) ? count : DEFAULT_CPU_COUNT;
}

export function normalizeMemoryMiB(mib: number): number {
  return MEMORY_MIB_OPTIONS.includes(mib) ? mib : DEFAULT_MEMORY_MIB;
}

export function normalizeDxEngine(engine: number): number {
  return Number.isInteger(engine) && engine >= DX_ENGINE_AUTO && engine <= DX_ENGINE_DXVK ?
    engine : DEFAULT_DX_ENGINE;
}

const DOMAIN: number = 0;
const TAG: string = 'WineTongSettings';
const STORE_FILE: string = 'winetong-settings.json';
// A schemaVersion other than the current one resets to defaults: the store
// keeps no migration table (same rule as AppLibraryStore). Version 8 moves
// the touchpad speed's 1.5x offset out of the default option and into the
// fixed sensitivity multiplier, so the stored slider value is neutral again.
// The app is unreleased, so no earlier value is carried across.
// Version 9 adds the default Direct3D engine. The audio field is optional
// in existing version 9 files and defaults to off.
const SCHEMA_VERSION: number = 9;

export interface AppSettings {
  keepScreenOn: boolean;
  followSystemTheme: boolean;
  darkPinned: boolean;
  highResolutionMode: boolean;
  windowsScale: number;
  cpuCount: number;
  guestMemoryMiB: number;
  touchpadByDefault: boolean;
  autoShowIme: boolean;
  touchpadSpeed: number;
  defaultDxEngine: number;
  audioEnabled: boolean;
}

interface SettingsFile extends AppSettings {
  schemaVersion: number;
}

// Field-level defaults for anything the JSON body carried with a wrong type.
// The theme pair goes through ThemePlan's adopt boundary (adoptDarkPinned):
// only an explicit false means light, anything else keeps dark — the
// appearance every pre-UI-1a build pinned. Pure.
function sanitizedFields(saved: SettingsFile): AppSettings {
  return {
    keepScreenOn: saved.keepScreenOn === true,
    followSystemTheme: saved.followSystemTheme !== false,
    darkPinned: adoptDarkPinned(saved.darkPinned),
    highResolutionMode: saved.highResolutionMode === true,
    windowsScale: WINDOWS_SCALE_OPTIONS.includes(saved.windowsScale) ? saved.windowsScale : DEFAULT_WINDOWS_SCALE,
    cpuCount: normalizeCpuCount(saved.cpuCount),
    guestMemoryMiB: normalizeMemoryMiB(saved.guestMemoryMiB),
    touchpadByDefault: saved.touchpadByDefault === true,
    autoShowIme: saved.autoShowIme === true,
    touchpadSpeed: normalizeTouchpadSpeed(saved.touchpadSpeed),
    defaultDxEngine: normalizeDxEngine(saved.defaultDxEngine),
    audioEnabled: saved.audioEnabled === true
  };
}

// Defaults, fresh on every call: the screen may sleep as usual; the launcher
// starts with the graphite theme; the desktop starts in touchpad mode (a
// finger moves the pointer without holding a button; taps click,
// double-tap-and-drag drags); the guest boots one vCPU; audio stays off.
// Pure.
function defaultSettings(): AppSettings {
  const settings: AppSettings = {
    keepScreenOn: false,
    followSystemTheme: true,
    darkPinned: true,
    highResolutionMode: false,
    windowsScale: DEFAULT_WINDOWS_SCALE,
    cpuCount: DEFAULT_CPU_COUNT,
    guestMemoryMiB: DEFAULT_MEMORY_MIB,
    touchpadByDefault: true,
    autoShowIme: false,
    touchpadSpeed: DEFAULT_TOUCHPAD_SPEED,
    defaultDxEngine: DEFAULT_DX_ENGINE,
    audioEnabled: false
  };
  return settings;
}

function storePath(context: common.Context): string {
  return context.filesDir + '/' + STORE_FILE;
}

// Missing file (first run) and unreadable/corrupt content both yield the
// defaults; a load never throws. A schemaVersion other than the current one
// resets to defaults: the store keeps no migration table, so a newer/older
// file is a documented one-time reset rather than silent reuse (same rule as
// AppLibraryStore).
export function loadSettings(context: common.Context): AppSettings {
  let text: string;
  try {
    text = fileIo.readTextSync(storePath(context));
  } catch (_) {
    return defaultSettings();
  }
  let parsed: SettingsFile;
  try {
    parsed = JSON.parse(text) as SettingsFile;
  } catch (error) {
    hilog.warn(DOMAIN, TAG, 'Corrupt settings JSON, using defaults: %{public}s', JSON.stringify(error));
    return defaultSettings();
  }
  if (!parsed || parsed.schemaVersion !== SCHEMA_VERSION) {
    hilog.warn(DOMAIN, TAG, 'Settings schema mismatch (found %{public}s), using defaults',
      JSON.stringify(parsed ? parsed.schemaVersion : parsed));
    return defaultSettings();
  }
  return sanitizedFields(parsed);
}

// Writes a temp file in the same directory, flushes and closes it, then
// renames over the target. Any failure leaves the previous file untouched,
// removes the temp copy and returns false.
export function saveSettings(context: common.Context, settings: AppSettings): boolean {
  const target: string = storePath(context);
  const temp: string = target + '.tmp';
  const document: SettingsFile = {
    schemaVersion: SCHEMA_VERSION,
    keepScreenOn: settings.keepScreenOn,
    followSystemTheme: settings.followSystemTheme,
    darkPinned: settings.darkPinned,
    highResolutionMode: settings.highResolutionMode,
    windowsScale: settings.windowsScale,
    cpuCount: settings.cpuCount,
    guestMemoryMiB: settings.guestMemoryMiB,
    touchpadByDefault: settings.touchpadByDefault,
    autoShowIme: settings.autoShowIme,
    touchpadSpeed: settings.touchpadSpeed,
    defaultDxEngine: settings.defaultDxEngine,
    audioEnabled: settings.audioEnabled
  };
  const payload: string = JSON.stringify(document);
  try {
    const file = fileIo.openSync(temp,
      fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
    try {
      fileIo.writeSync(file.fd, payload);
      fileIo.fsyncSync(file.fd);
    } finally {
      fileIo.closeSync(file);
    }
    fileIo.renameSync(temp, target);
    return true;
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Settings save failed: %{public}s', JSON.stringify(error));
    try {
      if (fileIo.accessSync(temp)) {
        fileIo.unlinkSync(temp);
      }
    } catch (_) {
    }
    return false;
  }
}

// Window-level keep-screen-on flag on the app's single window (the launcher
// and the desktop share it). Async; failures are logged and non-fatal.
export function applyKeepScreenOn(context: common.Context, keepOn: boolean): void {
  window.getLastWindow(context).then((win: window.Window) => {
    return win.setWindowKeepScreenOn(keepOn);
  }).catch((error: Object) => {
    hilog.warn(DOMAIN, TAG, 'Keep-screen-on apply failed: %{public}s', JSON.stringify(error));
  });
}
