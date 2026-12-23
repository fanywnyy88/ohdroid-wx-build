// The user's persisted settings in one object: the page holds it in a @State
// and the settings panel receives it as @ObjectLink. The port-forward rules
// are stored beside them as text.
import { common } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { DEFAULT_TOUCHPAD_SPEED, normalizeTouchpadSpeed } from './TouchpadPlan';

export const SETTINGS_STORE: string = 'ulix';
export const DPI_SCALE_MIN: number = 0.5;
export const DPI_SCALE_MAX: number = 2.0;
export const DPI_SCALE_STEP: number = 0.1;
export const DPI_MIN: number = 48;
export const DPI_MAX: number = 960;
export const DEFAULT_CPUS: number = 4;
export const MAX_CPUS: number = 8;
export const DEFAULT_MEMORY_GIB: number = 4;
export const MAX_MEMORY_GIB: number = 8;
export const GIB: number = 1024 * 1024 * 1024;

const FORWARDS_KEY: string = 'host_forwards';
const TOOLS_X_KEY: string = 'tools_norm_x';
const TOOLS_Y_KEY: string = 'tools_norm_y';
const TOOLS_COLLAPSED_KEY: string = 'tools_collapsed';
const TOUCHPAD_KEY: string = 'touchpad_enabled';
const AUTO_SHOW_IME_KEY: string = 'auto_show_ime';
const DPI_SCALE_KEY: string = 'dpi_scale';
const TOUCHPAD_SPEED_KEY: string = 'touchpad_speed';
const FORCE_FULLSCREEN_KEY: string = 'force_fullscreen';
const CPU_KEY: string = 'guest_cpus';
const MEMORY_KEY: string = 'guest_memory_gib';

@Observed
export class DesktopSettings {
  // Tools ball position, normalized to the desktop rectangle.
  toolsNormX: number = 0.94;
  toolsNormY: number = 0.90;
  toolsCollapsed: boolean = true;
  // The touchpad preference; the keyboard suspends it while it is open.
  touchpadEnabled: boolean = false;
  autoShowIme: boolean = false;
  dpiScale: number = 1.0;
  touchpadSpeed: number = DEFAULT_TOUCHPAD_SPEED;
  forceFullscreen: boolean = false;
  cpuCount: number = DEFAULT_CPUS;
  memoryGiB: number = DEFAULT_MEMORY_GIB;

  setDpiScale(value: number): void {
    this.dpiScale = Math.min(DPI_SCALE_MAX, Math.max(DPI_SCALE_MIN, value));
  }

  setTouchpadSpeed(value: number): void {
    this.touchpadSpeed = normalizeTouchpadSpeed(value);
  }

  setCpuCount(value: number): void {
    this.cpuCount = Math.min(MAX_CPUS, Math.max(1, Math.round(value)));
  }

  setMemoryGiB(value: number): void {
    this.memoryGiB = Math.min(MAX_MEMORY_GIB, Math.max(1, Math.round(value)));
  }

  setToolsPosition(x: number, y: number): void {
    this.toolsNormX = Math.min(0.98, Math.max(0.02, x));
    this.toolsNormY = Math.min(0.98, Math.max(0.02, y));
  }
}

// The effective DPI: the device baseline times the user scale, bounded to
// what the guest accepts.
export function effectiveDpi(baseline: number, scale: number): number {
  return Math.min(DPI_MAX, Math.max(DPI_MIN, Math.round(baseline * scale)));
}

// Loads the saved values into `settings` and returns the port-forward text.
export async function loadSettings(context: common.Context, settings: DesktopSettings): Promise<string> {
  let forwards = '';
  try {
    const store = await preferences.getPreferences(context, SETTINGS_STORE);
    const saved = await store.get(FORWARDS_KEY, '');
    if (typeof saved === 'string') forwards = saved;
    const x = await store.get(TOOLS_X_KEY, settings.toolsNormX);
    const y = await store.get(TOOLS_Y_KEY, settings.toolsNormY);
    if (typeof x === 'number' && Number.isFinite(x) && typeof y === 'number' && Number.isFinite(y)) {
      settings.setToolsPosition(x, y);
    }
    const collapsed = await store.get(TOOLS_COLLAPSED_KEY, settings.toolsCollapsed);
    if (typeof collapsed === 'boolean') settings.toolsCollapsed = collapsed;
    const touchpad = await store.get(TOUCHPAD_KEY, settings.touchpadEnabled);
    if (typeof touchpad === 'boolean') settings.touchpadEnabled = touchpad;
    settings.autoShowIme = (await store.get(AUTO_SHOW_IME_KEY, false)) === true;
    const dpiScale = await store.get(DPI_SCALE_KEY, settings.dpiScale);
    if (typeof dpiScale === 'number' && Number.isFinite(dpiScale)) settings.setDpiScale(dpiScale);
    const speed = await store.get(TOUCHPAD_SPEED_KEY, settings.touchpadSpeed);
    if (typeof speed === 'number' && Number.isFinite(speed)) settings.setTouchpadSpeed(speed);
    const forceFullscreen = await store.get(FORCE_FULLSCREEN_KEY, settings.forceFullscreen);
    if (typeof forceFullscreen === 'boolean') settings.forceFullscreen = forceFullscreen;
    const cpus = await store.get(CPU_KEY, settings.cpuCount);
    if (typeof cpus === 'number' && Number.isFinite(cpus)) settings.setCpuCount(cpus);
    const memory = await store.get(MEMORY_KEY, settings.memoryGiB);
    if (typeof memory === 'number' && Number.isFinite(memory)) settings.setMemoryGiB(memory);
  } catch (err) {
    hilog.warn(0x0000, 'Ulix', 'Cannot load preferences: %{public}s', JSON.stringify(err));
  }
  return forwards;
}

export async function saveSettings(context: common.Context, settings: DesktopSettings): Promise<void> {
  try {
    const store = await preferences.getPreferences(context, SETTINGS_STORE);
    await store.put(TOOLS_X_KEY, settings.toolsNormX);
    await store.put(TOOLS_Y_KEY, settings.toolsNormY);
    await store.put(TOOLS_COLLAPSED_KEY, settings.toolsCollapsed);
    await store.put(TOUCHPAD_KEY, settings.touchpadEnabled);
    await store.put(AUTO_SHOW_IME_KEY, settings.autoShowIme);
    await store.put(DPI_SCALE_KEY, settings.dpiScale);
    await store.put(TOUCHPAD_SPEED_KEY, settings.touchpadSpeed);
    await store.put(FORCE_FULLSCREEN_KEY, settings.forceFullscreen);
    await store.put(CPU_KEY, settings.cpuCount);
    await store.put(MEMORY_KEY, settings.memoryGiB);
    await store.flush();
  } catch (err) {
    hilog.warn(0x0000, 'Ulix', 'Cannot save settings: %{public}s', JSON.stringify(err));
  }
}

export async function saveForwards(context: common.Context, text: string): Promise<void> {
  try {
    const store = await preferences.getPreferences(context, SETTINGS_STORE);
    await store.put(FORWARDS_KEY, text);
    await store.flush();
  } catch (err) {
    hilog.warn(0x0000, 'Ulix', 'Cannot save port forwards: %{public}s', JSON.stringify(err));
  }
}
