// Persistent session diagnostics for field failures. The guest console tail
// alone cannot explain a start failure, a worker exit or an app kill: the app
// records what it launched, on which device, how far the boot got and how the
// worker ended. The record is written to filesDir on every phase change and
// rotated on the next start, so the export carries the last two sessions even
// when the process was killed.
import { common, bundleManager } from '@kit.AbilityKit';
import { deviceInfo } from '@kit.BasicServicesKit';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { BuildManifest } from './BuildManifest';
import { readBuildManifest } from './SystemInfo';

const DOMAIN: number = 0;
const TAG: string = 'WineTongDiagnostics';
const RECORD_FILE: string = 'session-diag.json';
const PREVIOUS_RECORD_FILE: string = 'session-diag.previous.json';
const CONSOLE_FILE: string = 'session-console.txt';
const PREVIOUS_CONSOLE_FILE: string = 'session-console.previous.txt';
const MAX_EVENTS: number = 64;
const MAX_MEMINFO_CHARS: number = 8192;

// One HWCAP bit of the cpuFeatures() text ("hwcap=0x… hwcap2=0x… …").
// FEAT_LSE is bit 8. Pure.
export function hostHasFeature(cpu: string, bit: number): boolean {
  const match = cpu.match(/hwcap=0x([0-9a-f]+)/);
  if (match === null) {
    return false;
  }
  const flags = BigInt('0x' + match[1]);
  return (flags & (BigInt(1) << BigInt(bit))) !== BigInt(0);
}

export interface SessionDiagEvent {
  at: number;
  phase: number;
  detail: string;
}

export interface SessionDiagApp {
  bundleName: string;
  versionName: string;
  versionCode: number;
  engine: string;
  manifest: BuildManifest | null;
}

export interface SessionDiagDevice {
  marketName: string;
  productModel: string;
  osFullName: string;
  sdkApiVersion: number;
  abiList: string;
  deviceType: string;
}

export interface SessionDiagLaunch {
  background: boolean;
  firstBoot: boolean;
  cpuCount: number;
  guestMemoryMiB: number;
  dpi: number;
  renderer: number;
  audio: boolean;
  highResolution: boolean;
  windowsScale: number;
  desktopWidth: number;
  desktopHeight: number;
  downloadUnauthorized: boolean;
}

export interface SessionDiagExit {
  error: number;
  entry: number;
  shutdown: number;
}

export interface SessionDiagRecord {
  schema: number;
  startedAt: number;
  completed: boolean;
  app: SessionDiagApp;
  device: SessionDiagDevice;
  launch: SessionDiagLaunch | null;
  cpu: string;
  meminfo: string;
  events: SessionDiagEvent[];
  startResult: number;
  exit: SessionDiagExit | null;
  failure: string;
}

export class SessionDiagnostics {
  private record: SessionDiagRecord | null = null;
  private path: string = '';
  private previousPath: string = '';
  private consolePath: string = '';
  private previousConsolePath: string = '';

  // Opens a new record. The previous one moves to the .previous slots first:
  // a failed or killed session stays exportable after the next start.
  begin(context: common.UIAbilityContext, background: boolean, firstBoot: boolean): void {
    this.path = context.filesDir + '/' + RECORD_FILE;
    this.previousPath = context.filesDir + '/' + PREVIOUS_RECORD_FILE;
    this.consolePath = context.filesDir + '/' + CONSOLE_FILE;
    this.previousConsolePath = context.filesDir + '/' + PREVIOUS_CONSOLE_FILE;
    this.rotate();
    const manifest = readBuildManifest(context);
    let bundleName = '';
    let versionName = '';
    let versionCode = 0;
    try {
      const info = bundleManager.getBundleInfoForSelfSync(
        bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT);
      bundleName = info.name;
      versionName = info.versionName;
      versionCode = info.versionCode;
    } catch (error) {
      hilog.warn(DOMAIN, TAG, 'Bundle info query failed: %{public}s', JSON.stringify(error));
    }
    this.record = {
      schema: 1,
      startedAt: Date.now(),
      completed: false,
      app: {
        bundleName: bundleName,
        versionName: versionName,
        versionCode: versionCode,
        engine: manifest !== null ? manifest.engine : '',
        manifest: manifest
      },
      device: {
        marketName: deviceInfo.marketName,
        productModel: deviceInfo.productModel,
        osFullName: deviceInfo.osFullName,
        sdkApiVersion: deviceInfo.sdkApiVersion,
        abiList: deviceInfo.abiList,
        deviceType: deviceInfo.deviceType
      },
      launch: null,
      cpu: '',
      meminfo: this.readMeminfo(),
      events: [],
      startResult: 0,
      exit: null,
      failure: ''
    };
    this.write();
  }

  event(phase: number, detail: string): void {
    if (this.record === null) return;
    if (this.record.events.length >= MAX_EVENTS) this.record.events.shift();
    this.record.events.push({ at: Date.now(), phase: phase, detail: detail });
    this.write();
  }

  lifecycle(detail: string): void {
    this.event(-1, detail);
  }

  setLaunch(launch: SessionDiagLaunch): void {
    if (this.record === null) return;
    this.record.launch = launch;
    this.write();
  }

  setCpu(cpu: string): void {
    if (this.record === null) return;
    this.record.cpu = cpu;
    this.write();
  }

  setStartResult(result: number): void {
    if (this.record === null) return;
    this.record.startResult = result;
    this.write();
  }

  setExit(error: number, entry: number, shutdown: number): void {
    if (this.record === null) return;
    this.record.exit = { error: error, entry: entry, shutdown: shutdown };
    this.write();
  }

  setFailure(detail: string): void {
    if (this.record === null) return;
    this.record.failure = detail;
    this.write();
  }

  // Marks the terminal states. A record left completed=false was killed or
  // replaced before it settled; the next begin keeps it as .previous.
  finish(): void {
    if (this.record === null) return;
    this.record.completed = true;
    this.write();
  }

  // Persists the bounded guest console tail at boot stages and failures.
  saveConsole(text: string): void {
    if (this.path.length === 0) return;
    this.writeText(this.consolePath, text);
  }

  exportText(): string {
    if (this.path.length === 0) return '';
    const parts: string[] = ['--- session diagnostics ---', this.readText(this.path)];
    if (fileIo.accessSync(this.previousPath)) {
      parts.push('--- previous session diagnostics ---');
      parts.push(this.readText(this.previousPath));
    }
    if (fileIo.accessSync(this.previousConsolePath)) {
      parts.push('--- previous session console tail ---');
      parts.push(this.readText(this.previousConsolePath));
    }
    return parts.join('\n');
  }

  private rotate(): void {
    this.copyIfExists(this.path, this.previousPath);
    this.copyIfExists(this.consolePath, this.previousConsolePath);
  }

  private copyIfExists(from: string, to: string): void {
    try {
      if (!fileIo.accessSync(from)) return;
      this.writeText(to, fileIo.readTextSync(from));
    } catch (error) {
      hilog.warn(DOMAIN, TAG, 'Diagnostics rotate failed: %{public}s', JSON.stringify(error));
    }
  }

  private write(): void {
    if (this.record === null) return;
    this.writeText(this.path, JSON.stringify(this.record));
  }

  private writeText(path: string, text: string): void {
    try {
      const file = fileIo.openSync(path,
        fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
      try {
        fileIo.writeSync(file.fd, text);
        fileIo.fsyncSync(file.fd);
      } finally {
        fileIo.closeSync(file);
      }
    } catch (error) {
      hilog.error(DOMAIN, TAG, 'Diagnostics write failed: %{public}s', JSON.stringify(error));
    }
  }

  private readText(path: string): string {
    try {
      return fileIo.readTextSync(path);
    } catch (_) {
      return '';
    }
  }

  private readMeminfo(): string {
    try {
      return fileIo.readTextSync('/proc/meminfo').substring(0, MAX_MEMINFO_CHARS);
    } catch (_) {
      return '';
    }
  }
}
