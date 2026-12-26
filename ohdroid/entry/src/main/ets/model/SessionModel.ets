// SPDX-License-Identifier: GPL-2.0-or-later
// The Ohdroid session: phases from Home to Running and back, the boot steps
// the guest console reports, the provisioning progress and the settings the
// home screen edits. The page owns the surface controller and the UI sheets;
// this model owns everything the session does with the runtime.
import { abilityAccessCtrl, bundleManager, common, Permissions } from '@kit.AbilityKit';
import { display, promptAction, window } from '@kit.ArkUI';
import { deviceInfo } from '@kit.BasicServicesKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import statfs from '@ohos.file.statvfs';
import { geoLocationManager } from '@kit.LocationKit';
import { connection } from '@kit.NetworkKit';
import { sensor, vibrator } from '@kit.SensorServiceKit';
import { util } from '@kit.ArkTS';
import { hidebug, hilog } from '@kit.PerformanceAnalysisKit';
import terminal from 'libohdroid_terminal.so';
import { BluetoothController } from './BluetoothController';
import { foldRotationCommand } from './FoldDisplayRotation';
import { GuestTools } from './GuestTools';
import { GuestProvisioner } from './GuestProvisioner';
import { readPhoneScreenArea, ScreenInsets } from './PhoneScreenArea';
import { SettingsStore } from './SettingsStore';

const POLL_MS: number = 33;
const MAX_LOG_CHARS: number = 65536;
const GIB: number = 1024 * 1024 * 1024;
const SLOW_START_SECONDS: number = 180;
// A first start has no usual to be slower than; Andarium tells it late.
const SLOW_FIRST_START_SECONDS: number = 480;
// A guest that asks for a reboot (Magisk's first-run setup does) restarts the
// VM. The limit keeps a boot loop from restarting the guest forever without
// the person seeing the end screen.
const GUEST_RESTART_DELAY_MS: number = 1500;
const GUEST_RESTART_LIMIT: number = 3;
// A window keeps resizing while it is dragged; the guest switches scanout
// only after the surface has held one extent this long.
const DISPLAY_SETTLE_MS: number = 300;
// The presented extent is read back every few polls, not every frame.
const DISPLAY_POLL_TICKS: number = 6;
// Kernarium's EdgesShape only accepts a camera cutout below 600 dp.
const LARGE_DISPLAY_MIN_DP: number = 600;
// The guest moves its cursor from relative reports and applies Android's own
// pointer acceleration. Two measured constants keep the cursor aligned with
// the host pointer:
// - move gain 1.36 guest pixels per wire unit at rest (a 976-unit report
//   after a pause moved the cursor 1326 px); host pointer deltas divided by
//   it move the guest cursor by the same screen distance.
// - warp gain 6.4066 after an origin clamp (37 -> 237.04, 147 -> 941.76,
//   221 -> 1415.91, exactly proportional): used once when the pointer enters
//   the picture to place the cursor on it.
const POINTER_MOVE_GAIN: number = 1.36;
const POINTER_WARP_GAIN: number = 6.4066;
// The lowest speed-control scale observed: the origin clamp must cover the
// display even when the guest processes it at this gain.
const POINTER_LOW_GAIN: number = 0.666;
const INITRAMFS: string = 'uml-android-initramfs.cpio.gz';
const MAGISK_INITRAMFS: string = 'uml-android-initramfs-magisk.cpio.gz';
const DATA_SEED: string = 'android-data-seed.img.gz';
const CMDLINE: string = 'android-cmdline.txt';
const SYSTEM_IMAGE: string = 'android-system.img';
const DATA_IMAGE: string = 'android-data.img';
// Written when Android shut the guest down itself, removed when a start opens
// the data disk for writing. A snapshot is only taken of a disk whose guest
// shut down cleanly, as Andarium refuses one after an unclean end.
const CLEAN_MARKER: string = 'android-data.clean';
// The names of the image this product used before the release-neutral ones;
// an erase removes them so the old disks do not stay on the device.
const LEGACY_DISKS: string[] = ['r28-system.img', 'r28-data.img'];

// The motion protocol's sensor period, inside the range its records carry.
function clampPeriod(us: number): number {
  if (!Number.isFinite(us) || us < 10000) return 10000;
  if (us > 1000000) return 1000000;
  return Math.round(us);
}

export enum Phase { Home, Booting, Running, Ended }
export enum EndKind { None, StoppedByUser, ShutDown, Failed, Restart }
export enum TouchKind { Down, Move, Up }
export enum DeviceCapability { Location, Microphone, Camera, Bluetooth }

// Matches UmlWorkerCameraState in worker_camera.h.
enum CameraNoticeState { Idle, BlockedInUse, Interrupted }
const CAMERA_PERMISSION: Permissions = 'ohos.permission.CAMERA';
const MICROPHONE_PERMISSION: Permissions = 'ohos.permission.MICROPHONE';
const BLUETOOTH_PERMISSION: Permissions = 'ohos.permission.ACCESS_BLUETOOTH';
const LOCATION_PERMISSION: Permissions = 'ohos.permission.LOCATION';
const APPROXIMATE_LOCATION_PERMISSION: Permissions = 'ohos.permission.APPROXIMATELY_LOCATION';

// One frame of the guest vibrator HAL, as the native client describes it.
interface HapticsFrame {
  kind: number;
  duration?: number;
  intensity?: number;
}

// What the guest's motion sub-HAL says applications use: the sensor mask and
// the periods the framework asked for, in microseconds.
interface MotionDemand {
  mask: number;
  accelUs: number;
  gyroUs: number;
}

// A snapshot of the data disk: the copy's name, when it was made, the space
// the copy uses and the system disk digest it was made on. Unlike Andarium's
// APFS clones, this filesystem has no copy-on-write, so a snapshot is a full
// copy of the data disk.
export class SnapshotInfo {
  id: string;
  name: string;
  created: number;
  size: number;
  release: string;

  constructor(id: string, name: string, created: number, size: number, release: string) {
    this.id = id;
    this.name = name;
    this.created = created;
    this.size = size;
    this.release = release;
  }
}

interface SnapshotRecord {
  name: string;
  created: number;
  release: string;
}

// A selectable Android density with a fallback pixel extent for startup
// when the window size is unavailable.
export class ResolutionChoice {
  scale: number;
  isNative: boolean;
  width: number;
  height: number;
  dpi: number;

  constructor(scale: number, isNative: boolean, width: number, height: number, dpi: number) {
    this.scale = scale;
    this.isNative = isNative;
    this.width = width;
    this.height = height;
    this.dpi = dpi;
  }
}

// Matches uml::ohos::InputAction in runtime/virtio/input_channel.hpp.
enum InputAction { Key, Motion, Wheel, Button, ReleaseAll, MotionAbs, TouchButton }

// HarmonyOS key codes from multimodalinput/oh_key_code.h. The native frontend
// maps them to the evdev codes the Android key layout reads.
export enum HarmonyKey {
  Home = 1,
  Back = 2,
  VolumeUp = 16,
  VolumeDown = 17,
  Power = 18,
  AppSelect = 2720,
}

function clamp(value: number, least: number, most: number): number {
  return Math.min(most, Math.max(least, value));
}

// The density scale a fresh install starts at: phones read best at 2.5;
// tablets and 2in1 keep 2.0.
function defaultDisplayScale(): number {
  return 2.0;
}

// "5.1 GB" for the storage message; a tenth gives enough precision at these
// sizes without a long number.
function gibText(bytes: number): string {
  const value = bytes / GIB;
  return value >= 10 ? `${Math.round(value)} GB` : `${value.toFixed(1)} GB`;
}

// A memory figure: GB with a tenth above a gigabyte, whole MB below.
function sizeText(bytes: number): string {
  if (bytes >= GIB) return `${(bytes / GIB).toFixed(1)} GB`;
  return `${Math.round(bytes / (1024 * 1024))} MB`;
}

// "2026-12-05 14:32" for a snapshot's time, in the device's own zone.
function snapshotStamp(ms: number): string {
  const date = new Date(ms);
  const pad = (value: number): string => (value < 10 ? `0${value}` : `${value}`);
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())} ` +
    `${pad(date.getHours())}:${pad(date.getMinutes())}`;
}

// A name Andarium accepts: at most 100 characters and no control characters.
// Empty is a new snapshot's default name, not an error.
function snapshotNameProblem(name: string): string {
  if (name.length > 100) return '快照名字最多 100 个字符。';
  for (let index = 0; index < name.length; index += 1) {
    const code = name.charCodeAt(index);
    if (code < 0x20 || code === 0x7f) return '快照名字不能包含换行、制表符等控制字符。';
  }
  return '';
}

// fileIo on this SDK has no text write call; open, write the whole text, close.
function writeTextFile(path: string, text: string): void {
  const file = fs.openSync(path, fs.OpenMode.CREATE | fs.OpenMode.TRUNC | fs.OpenMode.WRITE_ONLY);
  try {
    fs.writeSync(file.fd, text);
  } finally {
    fs.closeSync(file);
  }
}

@Observed
export class SessionModel {
  phase: Phase = Phase.Home;
  endKind: EndKind = EndKind.None;
  bootStage: number = 0;
  provision: number = -1;
  elapsed: number = 0;
  consoleText: string = '';
  lastBootLog: string = '';
  private lastBootLogSave: number = 0;
  errorText: string = '';
  started: boolean = false;
  frameShown: boolean = false;
  // Android has reported sys.boot_completed; the boot screen ends only then,
  // as Andarium's does.
  bootCompleted: boolean = false;
  slowStart: boolean = false;
  stopping: boolean = false;
  sideKeysOpen: boolean = false;
  vcpus: number = 6;
  memoryGiB: number = 4;
  // The data disk only grows; the guest grows its filesystem at the next boot.
  dataGiB: number = 8;
  dataCapacityGiB: number = 0;
  dataUsedBytes: number = -1;
  private dataUsageSampledAt: number = 0;
  // The guest display's scale of the display's points: 1.0 is the smallest
  // text, the display's native scale the largest; stored as the factor so a
  // different screen resolves to its nearest choice. Phones start at 2.5,
  // near the host's element size; tablets and 2in1 start at 2.0.
  displayScale: number = defaultDisplayScale();
  guestTools: GuestTools = new GuestTools();
  provisioner: GuestProvisioner = new GuestProvisioner();
  // ADB over the network: the listener the Developer toggle opens for adb
  // clients, each of which is joined to the guest's adbd over vsock.
  adbOn: boolean = false;
  adbBusy: boolean = false;
  adbAddress: string = '';
  adbNote: string = '';
  // Android's vibrator on this device's motor, as Andarium's Haptics switch.
  hapticsOn: boolean = true;
  hapticsAvailable: boolean = true;
  private hapticsActive: boolean = false;
  private foreground: boolean = true;
  // Android's location on this device's location service, as Andarium's
  // Location row. Nothing is located until it is turned on.
  locationOn: boolean = false;
  locationNote: string = '';
  microphoneOn: boolean = false;
  microphonePermissionGranted: boolean = false;
  locationPermissionGranted: boolean = false;
  bluetoothPermissionGranted: boolean = false;
  devicePermissionBusy: boolean = false;
  // Android's Bluetooth LE on this device's radio, as Andarium's Bluetooth LE
  // switch: off for a new guest, read once when the guest starts, and absent
  // from the boot unless it is on.
  bluetoothOn: boolean = false;
  // Android's camera on this device's cameras, as Andarium's Camera switch:
  // off for a new guest, read once when the guest starts, and a start with it
  // off hands the guest black frames and a camera lens cover.
  cameraOn: boolean = false;
  cameraPermissionGranted: boolean = false;
  cameraNotice: string = '';
  private cameraNoticeState: CameraNoticeState = CameraNoticeState.Idle;
  private cameraNoticeTick: number = 0;
  private cameraRequestedAtStart: boolean = false;
  // Root: the default boot uses the release's stock init_boot ramdisk. The
  // switch only selects the Magisk-patched ramdisk on the next start; the
  // provisioner installs the Magisk app when that start boots.
  rootEnabled: boolean = false;
  // Use the same choice for the ramdisk and provisioning even if the switch
  // changes during a session.
  rootEnabledAtStart: boolean = false;
  // The statistics pill: the app's own CPU share, the guest's used memory and
  // the presented frame rate, read only while the pill is on.
  statsOn: boolean = false;
  statsCpu: number = -1;
  statsFps: number = -1;
  statsMemoryUsed: number = 0;
  statsMemoryTotal: number = 0;
  // The data disk's snapshots, newest first; a snapshot is a full copy of the
  // disk because the sandbox filesystem has no copy-on-write.
  snapshots: SnapshotInfo[] = [];
  snapshotsSpace: number = 0;
  snapshotsBusy: boolean = false;
  snapshotsNote: string = '';
  // Home's notice after a restore, as Andarium's "Snapshot restored" card;
  // it goes when dismissed, when the next start begins, or on an erase.
  snapshotNotice: string = '';
  private locationPrecise: boolean = false;
  private locationFeedActive: boolean = false;
  private locationFixSeen: boolean = false;
  private guestWantsLocation: boolean = false;
  private locationCallback?: (location: geoLocationManager.Location) => void;
  // Android's motion sensors on this device's sensors, over the guest's
  // motion HAL: the App reads a sensor only while an application uses it.
  private motionActive: boolean = false;
  private accelDemandUs: number = 0;
  private gyroDemandUs: number = 0;
  private accelIntervalNs: number = 0;
  private gyroIntervalNs: number = 0;
  private accelSubscribed: boolean = false;
  private gyroSubscribed: boolean = false;
  // Android's Bluetooth LE over the guest HAL on vsock 5561: the App is the
  // controller, through the page's HCI controller.
  private bluetooth?: BluetoothController;
  private bluetoothStreaming: boolean = false;
  // The host's game controllers reach the guest relay on vsock 5558; the
  // native bridge reads the Game Controller Kit and streams AGP1 frames.
  private gamepadStreaming: boolean = false;
  firstBoot: boolean = true;
  systemPrepared: boolean = false;
  surfaceAvailable: boolean = false;
  appVersion: string = '1.0.0';
  guestWidth: number = 0;
  guestHeight: number = 0;
  workerError: number = 0;
  workerEntry: number = 0;
  workerStage: string = '';
  shutdownCode: number = 0;

  private context?: common.UIAbilityContext;
  private store: SettingsStore = new SettingsStore();
  private poll: number = -1;
  private startedAt: number = 0;
  private generation: number = 0;
  private autoRestarts: number = 0;
  private stopRequested: boolean = false;
  private consoleVisible: boolean = false;
  private buffer: string = '';
  private repaint: boolean = false;
  private presentError: number = 0;
  private surfaceId: string = '';
  private surfaceWidth: number = 0;
  private surfaceHeight: number = 0;
  // The guest display follows the window: a stable surface extent becomes the
  // requested scanout, and the guest's actual extent is read back from the
  // presented frames.
  private resizeTargetWidth: number = 0;
  private resizeTargetHeight: number = 0;
  private resizeTargetAt: number = 0;
  private resizeRequestedWidth: number = 0;
  private resizeRequestedHeight: number = 0;
  private resizeRequestedAt: number = 0;
  private resizeReconnectTried: boolean = false;
  private extentPollTick: number = 0;
  private extentChangedAt: number = 0;
  private pointerGainValue: number = 0;
  private wireFracX: number = 0;
  private wireFracY: number = 0;
  private densityApplied: number = 0;
  private statsFramesBase: number = -1;
  private statsLastAt: number = 0;
  private statsMemoryBusy: boolean = false;
  private displayEdgesRevision: number = 0;
  private expandedRotation?: boolean;
  private expandedRotationValue: number = -1;
  private hostRotationValue: number = 0;
  private stageTail: string = '';
  private kernelPattern: RegExp = new RegExp('Linux version');
  private androidPattern: RegExp = new RegExp('zygote|system_server|boot_completed', 'i');
  // init logs this to the kernel console when Android finishes booting.
  private bootCompletedPattern: RegExp = new RegExp('sys\\.boot_completed=1');
  private mirrorTail: string = '';
  private mirrorContext: string[] = [];
  // The console's own log mirror. `servicemanager` is left out: a boot prints
  // thousands of its lines, and the mirror runs on the page's thread, where
  // the Bluetooth stream and the input polling also live.
  private mirrorPattern: RegExp = new RegExp(
    'zygote|surfaceflinger|system_server|signal|fault|SIGILL|SIGSEGV|SIGABRT|tombstone|FATAL|abort|watchdog|boot_completed',
    'i');
  private mirrorHardPattern: RegExp = new RegExp(
    'signal|fault|SIGILL|SIGSEGV|SIGABRT|tombstone|FATAL|abort|crash',
    'i');

  attach(context: common.UIAbilityContext): void {
    this.context = context;
    this.refreshDisplayRotation();
    this.guestTools.attach(context);
    this.provisioner.attach(context);
    this.appVersion = this.versionName();
    this.store.open(context);
    this.showPreviousCrash(context);
    this.vcpus = clamp(this.store.number('vcpus', 6), 1, 16);
    this.memoryGiB = clamp(this.store.number('memory_gib', 4), 2, 8);
    const data = this.store.number('data_gib', 8);
    this.dataGiB = data >= 4 && data <= 128 && data % 4 === 0 ? data : 8;
    this.refreshDataCapacity();
    this.dataUsedBytes = this.dataCapacityGiB > 0 ? this.store.number('data_used_bytes', -1) : -1;
    const displayScale = this.store.number('display_scale', defaultDisplayScale());
    this.displayScale = Number.isFinite(displayScale) && displayScale > 0 ? displayScale : defaultDisplayScale();
    this.hapticsOn = this.store.flag('haptics_on', true);
    this.hapticsAvailable = this.queryHapticsAvailable();
    this.locationOn = this.store.flag('location_on', false);
    this.bluetoothOn = this.store.flag('bluetooth_on', false);
    this.cameraOn = this.store.flag('camera_on', false);
    this.refreshDevicePermissions();
    this.microphoneOn = this.store.flag('microphone_on', this.microphonePermissionGranted);
    this.rootEnabled = this.store.flag('root_enabled', false);
    this.statsOn = this.store.flag('stats_on', false);
    try {
      this.systemPrepared = fs.accessSync(context.filesDir + '/' + SYSTEM_IMAGE);
    } catch (err) {
      this.systemPrepared = false;
    }
    this.refreshSnapshots();
  }

  private showPreviousCrash(context: common.UIAbilityContext): void {
    let crash = '';
    let tail = '';
    let a32 = '';
    try {
      const path = `${context.cacheDir}/uml-crash.txt`;
      crash = fs.readTextSync(path);
      fs.unlinkSync(path);
    } catch (err) {
      // No signal record from the previous run.
    }
    try {
      const path = `${context.cacheDir}/uml-a32-trace.txt`;
      a32 = fs.readTextSync(path);
      fs.unlinkSync(path);
    } catch (err) {
      // No AArch32 record from the previous run.
    }
    try {
      const path = `${context.filesDir}/uml-last-console.txt`;
      tail = fs.readTextSync(path);
      fs.unlinkSync(path);
    } catch (err) {
      // No console record from the previous run.
    }
    if (tail.length > 2400) tail = tail.slice(tail.length - 2400);
    let report = crash;
    if (a32.length > 0) {
      report += `${report.length > 0 ? '\n' : ''}--- AArch32 轨迹 ---\n${a32}`;
    }
    if (tail.length > 0) {
      report += `${report.length > 0 ? '\n' : ''}--- 上次控制台末尾 ---\n${tail}`;
    }
    if (report.length === 0) return;
    this.lastBootLog = report.length > 1500 ? report.slice(report.length - 1500) : report;
    setTimeout(() => {
      promptAction.showDialog({
        title: crash.length > 0 ? '上次运行异常' : '上次启动日志',
        message: report,
        buttons: [{ text: '好', color: '#FFFFFF' }],
      }).catch((err: Object) => {
        hilog.warn(0x0000, 'Ohdroid', 'crash report dialog: %{public}s', String(err));
      });
    }, 400);
  }

  private saveBootLog(): void {
    const context = this.context;
    if (context === undefined) return;
    const now = Date.now();
    if (now - this.lastBootLogSave < 80) return;
    this.lastBootLogSave = now;
    try {
      const file = fs.openSync(`${context.filesDir}/uml-last-console.txt`,
        fs.OpenMode.CREATE | fs.OpenMode.WRITE_ONLY | fs.OpenMode.TRUNC);
      try {
        fs.writeSync(file.fd, this.buffer.slice(-4000));
      } finally {
        fs.closeSync(file);
      }
    } catch (err) {
      // Logging must never disturb the boot.
    }
  }

  beginPolling(): void {
    if (this.poll >= 0) return;
    this.poll = setInterval(() => {
      this.tick();
    }, POLL_MS);
  }

  endPolling(): void {
    if (this.poll >= 0) clearInterval(this.poll);
    this.poll = -1;
  }

  setSurface(id: string, width: number, height: number): void {
    if (this.surfaceId === id && this.surfaceWidth === width && this.surfaceHeight === height) return;
    this.surfaceId = id;
    this.surfaceWidth = width;
    this.surfaceHeight = height;
    this.repaint = true;
    this.surfaceAvailable = id !== '' && width > 0 && height > 0;
    const panel = this.panelExtent(width, height);
    if (this.surfaceAvailable && (panel[0] !== this.resizeTargetWidth || panel[1] !== this.resizeTargetHeight)) {
      this.resizeTargetWidth = panel[0];
      this.resizeTargetHeight = panel[1];
      this.resizeTargetAt = Date.now();
    }
  }

  clearSurface(id: string): void {
    if (this.surfaceId === id) {
      this.surfaceId = '';
      this.surfaceAvailable = false;
    }
  }

  surfaceReady(): boolean {
    return this.surfaceId !== '' && this.surfaceWidth > 0 && this.surfaceHeight > 0;
  }

  // The resolutions the display offers, least first; the last is the
  // display's own pixels. A screen at or below one guest pixel per point has
  // the one choice. Andarium drops a step within a quarter of native, and so
  // does this list.
  resolutionChoices(): ResolutionChoice[] {
    let pixelWidth = 0;
    let pixelHeight = 0;
    let density = 1;
    try {
      const info = display.getDefaultDisplaySync();
      pixelWidth = info.width;
      pixelHeight = info.height;
      density = info.densityPixels > 0 ? info.densityPixels : 1;
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot read the display size: %{public}s', JSON.stringify(err));
      pixelWidth = this.surfaceWidth;
      pixelHeight = this.surfaceHeight;
    }
    if (pixelWidth <= 0 || pixelHeight <= 0) return [];
    const pointsWidth = pixelWidth / density;
    const pointsHeight = pixelHeight / density;
    const scales: number[] = [];
    if (density <= 1 + 1e-6) {
      scales.push(density);
    } else {
      scales.push(1);
      for (let next = 1.5; next <= density - 0.25 + 1e-6; next += 0.5)
        scales.push(Math.round(next * 1000) / 1000);
      scales.push(density);
    }
    const choices: ResolutionChoice[] = [];
    for (let index = 0; index < scales.length; ++index) {
      const scale = scales[index];
      const native = scales.length > 1 && index === scales.length - 1;
      const width = native ? pixelWidth : Math.floor(pointsWidth * scale);
      const height = native ? pixelHeight : Math.floor(pointsHeight * scale);
      choices.push(new ResolutionChoice(scale, native,
        Math.max(2, width - width % 2), Math.max(2, height - height % 2),
        Math.round(160 * scale)));
    }
    if (deviceInfo.deviceType !== deviceInfo.DeviceTypes.TYPE_PHONE) return choices;
    const minDpi = Math.floor(Math.min(pixelWidth, pixelHeight) * 160 / LARGE_DISPLAY_MIN_DP) + 1;
    const phoneChoices = choices.filter((choice: ResolutionChoice) => choice.dpi >= minDpi);
    if (phoneChoices.length < choices.length && (phoneChoices[0]?.dpi ?? 0) !== minDpi) {
      phoneChoices.unshift(new ResolutionChoice(minDpi / 160, false, pixelWidth, pixelHeight, minDpi));
    }
    return phoneChoices;
  }

  // The stored choice nearest the display's list, as Andarium resolves a
  // choice made on another screen.
  resolutionIndex(): number {
    const choices = this.resolutionChoices();
    if (choices.length === 0) return -1;
    let best = 0;
    for (let index = 1; index < choices.length; ++index) {
      if (Math.abs(choices[index].scale - this.displayScale) <
        Math.abs(choices[best].scale - this.displayScale) - 1e-9)
        best = index;
    }
    return best;
  }

  currentResolution(): ResolutionChoice | undefined {
    const choices = this.resolutionChoices();
    const index = this.resolutionIndex();
    return index >= 0 ? choices[index] : undefined;
  }

  interfaceSizeSummary(): string {
    const choice = this.currentResolution();
    return choice === undefined ? '' : `${choice.dpi} DPI`;
  }

  accessPassword(): string {
    return this.store.text('access_password', '');
  }

  setAccessPassword(value: string): void {
    this.store.put('access_password', value);
  }

  // The next Android session applies the saved density scale.
  setDisplayScale(scale: number): void {
    this.displayScale = Number.isFinite(scale) && scale > 0 ? scale : defaultDisplayScale();
    this.store.put('display_scale', this.displayScale);
  }

  // The display rotation the guest is given, in quarter turns. The guest
  // virtual panel keeps the host panel's natural orientation. Android's
  // camera transform subtracts the display rotation while the HarmonyOS
  // camera transform adds it, so the guest display is turned against the
  // host display; the guest camera preview then agrees with the host camera
  // preview at every device rotation. The window is transposed whenever the
  // display is a quarter turn, and the negated value has the same parity.
  // The page refreshes the value on display changes; every frame reads the
  // cache.
  displayRotation(): number {
    return this.hostRotationValue;
  }

  refreshDisplayRotation(): number {
    try {
      const host: number = display.getDefaultDisplaySync().rotation;
      this.hostRotationValue = (((4 - host) % 4) + 4) % 4;
    } catch (err) {
      this.hostRotationValue = 0;
    }
    return this.hostRotationValue;
  }

  // The rotation the presenter and the touch mapping apply. While the guest
  // display is locked to the host fold, it is the guest display rotation.
  // In the folded state the guest owns its rotation again, and the scanout
  // is presented as composed, as before.
  presentRotation(): number {
    return this.expandedRotation === true ? this.hostRotationValue : 0;
  }

  private panelExtent(width: number, height: number): number[] {
    return this.displayRotation() % 2 === 1 ? [height, width] : [width, height];
  }

  // The guest display follows the window; the session boots at the guest
  // panel's pixel size when the surface is known (the start waits for it),
  // and the chosen scale only picks the density. The display's own extent is
  // the fallback.
  guestExtent(): number[] {
    if (this.surfaceWidth >= 64 && this.surfaceHeight >= 64) {
      return this.panelExtent(this.surfaceWidth, this.surfaceHeight);
    }
    const choice = this.currentResolution();
    if (choice === undefined) return [0, 0];
    return this.panelExtent(choice.width, choice.height);
  }

  // The guest logical display in pixels: the window surface, which stays
  // equal to the guest's logical extent at every display rotation.
  logicalExtent(): number[] {
    if (this.surfaceWidth >= 64 && this.surfaceHeight >= 64) {
      return [this.surfaceWidth, this.surfaceHeight];
    }
    return [this.guestWidth, this.guestHeight];
  }

  private readyForDisplayEdges(): boolean {
    const panel = this.panelExtent(this.surfaceWidth, this.surfaceHeight);
    return this.densityApplied > 0 && this.surfaceReady() &&
      this.guestWidth === panel[0] && this.guestHeight === panel[1] &&
      Date.now() - Math.max(this.resizeTargetAt, this.extentChangedAt) >= 800;
  }

  async updateFoldRotation(expanded: boolean): Promise<void> {
    const rotation = this.refreshDisplayRotation();
    if (!this.started || this.stopping || this.phase !== Phase.Running ||
      (this.expandedRotation === expanded && this.expandedRotationValue === rotation)) return;
    const session = this.generation;
    try {
      const result = await terminal.adbShell(foldRotationCommand(expanded, rotation));
      if (session !== this.generation || this.phase !== Phase.Running || this.stopping) return;
      if (result.trim().split('\n').pop() === 'applied') {
        this.expandedRotation = expanded;
        this.expandedRotationValue = rotation;
        hilog.info(0, 'Ohdroid', 'fold display rotation: %{public}s guest-turn=%{public}d',
          expanded ? 'host' : 'guest', rotation);
      } else {
        hilog.warn(0, 'Ohdroid', 'fold display rotation was not applied');
      }
    } catch (err) {
      hilog.warn(0, 'Ohdroid', 'cannot update fold display rotation: %{public}s', JSON.stringify(err));
    }
  }

  async updateDisplayEdges(body: string, isCurrent: () => boolean): Promise<boolean> {
    if (!this.started || this.stopping || this.phase !== Phase.Running) return false;
    const session = this.generation;
    // Kernarium verifies against the current Android mode. The host's safe
    // padding can resize the surface, so wait for the guest to adopt it.
    const deadline = Date.now() + 7000;
    while (body !== 'off' && !this.readyForDisplayEdges() && Date.now() < deadline &&
      session === this.generation && !this.stopping && isCurrent()) {
      await new Promise<void>((resolve) => { setTimeout(() => resolve(), 100); });
    }
    if (session !== this.generation || this.phase !== Phase.Running || this.stopping || !isCurrent() ||
      (body !== 'off' && !this.readyForDisplayEdges())) return false;
    this.displayEdgesRevision = this.displayEdgesRevision % 99999 + 1;
    const id = Math.floor(Math.random() * 0x100000000).toString(16).padStart(8, '0');
    const prefix = `v=1 n=${id} g=${this.displayEdgesRevision} `;
    // Kernarium's EdgesProtocol v1 exchanges a request and final answer over
    // the private guest shell. Only the single, running Android owner may apply it.
    const command = 'u=$(am get-current-user); r=$(pm list users | grep -c running); ' +
      'if [ "$u" != 0 ] || [ "$r" != 1 ]; then exit 5; fi; ' +
      `settings put global kernarium_display_edges '${prefix}m=a ${body}' || exit 6; ` +
      'i=0; while [ $i -lt 300 ]; do s=$(getprop sys.kernarium.edges.state); ' +
      `case "$s" in '${prefix}'*' s=pending') ;; '${prefix}'*) echo "$s"; exit;; esac; ` +
      'i=$((i+1)); sleep 0.1; done';
    try {
      const answer = (await terminal.adbShell(command)).trim();
      if (session !== this.generation || this.phase !== Phase.Running) return false;
      hilog.info(0, 'Ohdroid', 'display edges: %{public}s', answer);
      return answer.startsWith(prefix) && answer.endsWith(body === 'off' ? ' s=off' : ' s=applied');
    } catch (err) {
      hilog.warn(0, 'Ohdroid', 'cannot send display edges: %{public}s', JSON.stringify(err));
      return false;
    }
  }

  // What keeps the next start from beginning, as Andarium refuses one on a
  // full disk. The system image is written once; the data image grows to the
  // chosen size. The check keeps a quarter GiB of the host's own free space.
  startProblem(): string {
    const context = this.context;
    if (context === undefined) return '无法获取应用上下文。';
    let needed = 0;
    try {
      const systemPath = `${context.filesDir}/${SYSTEM_IMAGE}`;
      let systemExists = false;
      try {
        systemExists = fs.accessSync(systemPath);
      } catch (err) {
        systemExists = false;
      }
      if (!systemExists) {
        const system = context.resourceManager.getRawFdSync(SYSTEM_IMAGE);
        needed += system.length;
        context.resourceManager.closeRawFdSync(SYSTEM_IMAGE);
      }
      const dataPath = `${context.filesDir}/${DATA_IMAGE}`;
      let dataSize = 0;
      try {
        dataSize = fs.statSync(dataPath).size;
      } catch (err) {
        dataSize = 0;
      }
      needed += Math.max(0, this.dataGiB * GIB - dataSize);
      const free = statfs.getFreeSizeSync(context.filesDir);
      if (needed > 0 && free < needed + GIB / 4) {
        const snapshots = this.snapshots.length > 0 ? '也可以删除快照释放空间。' : '';
        return `启动需要 ${gibText(needed)} 可用空间，当前只有 ${gibText(free)}。请清理系统空间后重试。${snapshots}`;
      }
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot check the free space: %{public}s', JSON.stringify(err));
    }
    return '';
  }

  // The digest of the packaged system disk, staged beside it by the build.
  // Provisioning compares it with the marker beside the device's copy, so a
  // new release replaces the disk even when its size has not changed.
  private systemDigest(): string {
    const context = this.context;
    if (context === undefined) return '';
    try {
      const bytes = context.resourceManager.getRawFileContentSync('android-system.sha256');
      return util.TextDecoder.create('utf-8').decodeToString(bytes).trim();
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot read the system digest: %{public}s', JSON.stringify(err));
      return '';
    }
  }

  private async bootPhoneEdges(context: common.UIAbilityContext, generation: number): Promise<string> {
    if (deviceInfo.deviceType !== deviceInfo.DeviceTypes.TYPE_PHONE) return '';
    try {
      const main = await window.getLastWindow(context);
      const deadline = Date.now() + 1500;
      while (generation === this.generation && Date.now() < deadline) {
        const screen = display.getDefaultDisplaySync();
        if (screen.rotation !== 0 || screen.width >= screen.height) return '';
        if (this.surfaceWidth === screen.width && this.surfaceHeight === screen.height &&
          Date.now() - this.resizeTargetAt >= DISPLAY_SETTLE_MS) {
          const area = await readPhoneScreenArea(main, new ScreenInsets());
          const current = display.getDefaultDisplaySync();
          if (current.rotation === screen.rotation && current.width === this.surfaceWidth &&
            current.height === this.surfaceHeight && area.boot.startsWith(`1/${current.width}x${current.height}/`)) {
            return area.boot;
          }
        }
        await new Promise<void>((resolve) => setTimeout(resolve, 50));
      }
    } catch (err) {
      hilog.warn(0, 'Ohdroid', 'cannot read Android boot edges: %{public}s', JSON.stringify(err));
    }
    return '';
  }

  async start(): Promise<void> {
    if (this.started || this.phase === Phase.Booting) return;
    const context = this.context;
    if (context === undefined) {
      this.fail('无法获取应用上下文');
      return;
    }
    // Erasing the virtual device ends polling through shutdown(); a start
    // that follows must bring the session loop back, or nothing reads the
    // console, presents the guest frames or notices boot_completed.
    this.beginPolling();
    // The guest is about to write to the data disk; its clean mark no longer
    // describes it.
    this.setDataClean(false);
    this.snapshotNotice = '';
    this.generation += 1;
    const generation = this.generation;
    // The disk is provisioned on this start when no system image is in place
    // yet; the boot screen says so until the session ends.
    this.firstBoot = !this.systemPrepared;
    this.phase = Phase.Booting;
    this.syncHaptics();
    this.endKind = EndKind.None;
    this.bootStage = 0;
    this.provision = -1;
    this.elapsed = 0;
    this.startedAt = Date.now();
    this.errorText = '';
    this.frameShown = false;
    this.bootCompleted = false;
    this.densityApplied = 0;
    this.expandedRotation = undefined;
    this.expandedRotationValue = -1;
    this.slowStart = false;
    this.stopping = false;
    this.stopRequested = false;
    this.started = false;
    this.cameraNotice = '';
    this.cameraNoticeState = CameraNoticeState.Idle;
    this.cameraNoticeTick = 0;
    this.dataUsageSampledAt = 0;
    this.workerError = 0;
    this.workerEntry = 0;
    this.workerStage = '';
    this.shutdownCode = 0;
    this.repaint = true;
    this.presentError = 0;
    this.buffer = '';
    this.consoleText = '';
    this.stageTail = '';
    // The XComponent mounts with the boot screen; wait for its surface before
    // fixing the guest extent the session runs at.
    if (!await this.waitForSurface(5000)) {
      this.fail('显示表面未就绪。');
      return;
    }
    if (generation !== this.generation) return;
    try {
      const manager = context.resourceManager;
      const system = manager.getRawFdSync(SYSTEM_IMAGE);
      try {
        const prepared = await terminal.provisionSystem(context.filesDir, system.fd,
          system.offset, system.length, this.systemDigest());
        if (generation !== this.generation) return;
        if (prepared < 0) {
          this.workerError = prepared;
          this.fail(`系统镜像准备失败（${prepared}）。`);
          return;
        }
        this.systemPrepared = true;
      } finally {
        manager.closeRawFdSync(SYSTEM_IMAGE);
      }
      const bootEdges = await this.bootPhoneEdges(context, generation);
      if (generation !== this.generation) return;
      this.refreshDisplayRotation();
      const extent = this.guestExtent();
      if (extent[0] <= 0 || extent[1] <= 0) {
        this.fail('无法确定显示尺寸。');
        return;
      }
      this.guestWidth = extent[0];
      this.guestHeight = extent[1];
      this.extentChangedAt = Date.now();
      this.bootStage = 1;
      const initramfsName = INITRAMFS;
      const initramfs = manager.getRawFdSync(initramfsName);
      const seed = manager.getRawFdSync(DATA_SEED);
      const cmdline = manager.getRawFdSync(CMDLINE);
      try {
        this.refreshDevicePermissions();
        this.cameraRequestedAtStart = this.cameraOn;
        const bluetoothEnabled = this.bluetoothOn && this.bluetoothPermissionGranted;
        const dpi = this.currentResolution()?.dpi ?? 320;
        if (deviceInfo.deviceType === deviceInfo.DeviceTypes.TYPE_PHONE) {
          terminal.setenv('UML_OHOS_SCANOUT_EDID_DPI', dpi.toString());
        }
        const pid = terminal.start(context.cacheDir, context.filesDir,
          initramfs.fd, initramfs.offset, initramfs.length,
          seed.fd, seed.offset, seed.length,
          cmdline.fd, cmdline.offset, cmdline.length,
          this.guestWidth, this.guestHeight, this.vcpus, this.memoryGiB * GIB,
          this.dataGiB * GIB, bluetoothEnabled, this.cameraRequestedAtStart && this.cameraPermissionGranted,
          this.microphoneOn && this.microphonePermissionGranted, dpi, bootEdges);
        if (pid < 0) {
          this.workerError = pid;
          this.fail(`无法启动 Android 会话（${pid}）。`);
          return;
        }
        this.started = true;
        this.pointerGainValue = 0;
        this.wireFracX = 0;
        this.wireFracY = 0;
        this.resizeRequestedWidth = 0;
        this.resizeRequestedHeight = 0;
        // Android powers its GNSS receiver when a location client opens it;
        // the App's feed follows that power, not the session.
        this.guestWantsLocation = false;
        terminal.gnssSetPowerHook((powered: boolean) => {
          hilog.info(0x0000, 'Ohdroid', 'guest %{public}s the location receiver',
            powered ? 'opened' : 'closed');
          this.guestWantsLocation = powered;
          this.syncLocationFeed();
        });
        this.syncLocationFeed();
        this.syncMotion();
        if (bluetoothEnabled) this.startBluetooth();
        this.startGamepad();
        const shown = this.logicalExtent();
        this.appendConsole(`[ohdroid] 会话已启动 pid=${pid}，显示 ${shown[0]}x${shown[1]}\n`);
        hilog.info(0x0000, 'Ohdroid', 'android session started pid=%{public}d extent=%{public}dx%{public}d',
          pid, this.guestWidth, this.guestHeight);
      } finally {
        manager.closeRawFdSync(initramfsName);
        manager.closeRawFdSync(DATA_SEED);
        manager.closeRawFdSync(CMDLINE);
      }
    } catch (err) {
      this.fail(`无法打开启动资源：${JSON.stringify(err)}`);
      hilog.error(0x0000, 'Ohdroid', 'cannot open boot media: %{public}s', JSON.stringify(err));
    }
  }

  stopGuest(): void {
    if (!this.started || this.stopping) return;
    this.stopAdbBridge();
    this.stopping = true;
    this.stopRequested = true;
    this.slowStart = false;
    const result = terminal.stopGuest();
    if (result < 0) {
      this.stopping = false;
      this.stopRequested = false;
      hilog.warn(0x0000, 'Ohdroid', 'stop guest request failed errno=%{public}d', -result);
    }
  }

  async restart(): Promise<void> {
    if (this.phase !== Phase.Ended) return;
    this.phase = Phase.Home;
    this.endKind = EndKind.None;
    this.errorText = '';
    await this.start();
  }

  // Erasing the virtual device: the guest is stopped (a running one gets the
  // same graceful stop as the Stop button, bounded), both of its disks are
  // deleted, and the next start provisions them again like a first boot. The
  // App's own settings stay.
  async eraseVirtualDevice(): Promise<void> {
    if (this.started && !this.stopping) {
      this.stopGuest();
      const deadline = Date.now() + 20000;
      while (this.started && Date.now() < deadline)
        await new Promise<void>((resolve) => setTimeout(resolve, 200));
    }
    this.shutdown();
    const context = this.context;
    if (context !== undefined) {
      const disks = [SYSTEM_IMAGE, DATA_IMAGE, DATA_IMAGE + '.lock', 'android-system.digest',
        CLEAN_MARKER, 'r28-data.img.lock'].concat(LEGACY_DISKS);
      for (const name of disks) {
        try {
          fs.unlinkSync(context.filesDir + '/' + name);
        } catch (err) {
          // A disk that is already gone is what an erased device has.
        }
      }
      // The snapshots are the guest's data too.
      try {
        fs.rmdirSync(context.filesDir + '/snapshots');
      } catch (err) {
        // No snapshots is what an erased device has.
      }
    }
    this.snapshots = [];
    this.snapshotsSpace = 0;
    this.snapshotsNote = '';
    this.snapshotNotice = '';
    this.systemPrepared = false;
    this.resetDataUsage();
    this.firstBoot = true;
    this.phase = Phase.Home;
    this.endKind = EndKind.None;
    this.errorText = '';
    this.provision = -1;
    this.bootStage = 0;
    hilog.info(0x0000, 'Ohdroid', 'virtual device erased');
  }

  // The provisioned disk, or the packaged digest if there is no marker yet.
  private provisionedDigest(): string {
    const context = this.context;
    if (context === undefined) return '';
    try {
      return fs.readTextSync(context.filesDir + '/android-system.digest').trim();
    } catch (err) {
      return this.systemDigest();
    }
  }

  private matchesSnapshotBase(release: string, current: string): boolean {
    if (current !== this.systemDigest()) return false;
    const context = this.context;
    if (context === undefined) return false;
    try {
      const bytes = context.resourceManager.getRawFileContentSync('android-snapshot-base.sha256');
      return util.TextDecoder.create('utf-8').decodeToString(bytes).trim().split('\n').includes(release);
    } catch (err) {
      return false;
    }
  }

  private dataDiskExists(): boolean {
    const context = this.context;
    if (context === undefined) return false;
    try {
      return fs.accessSync(`${context.filesDir}/${DATA_IMAGE}`);
    } catch (err) {
      return false;
    }
  }

  // Whether the data disk was left by a guest that shut itself down. A start
  // opens the disk for writing, so the mark does not survive one.
  private dataClean(): boolean {
    const context = this.context;
    if (context === undefined) return false;
    try {
      return fs.accessSync(`${context.filesDir}/${CLEAN_MARKER}`);
    } catch (err) {
      return false;
    }
  }

  private setDataClean(clean: boolean): void {
    const context = this.context;
    if (context === undefined) return;
    const path = `${context.filesDir}/${CLEAN_MARKER}`;
    if (clean) {
      writeTextFile(path, 'clean\n');
      return;
    }
    try {
      fs.unlinkSync(path);
    } catch (err) {
      // An already absent mark is what a dirty disk has.
    }
  }

  // Why a snapshot cannot be taken now; empty when it can. The sheet puts the
  // reason above its Take snapshot button, as Andarium does.
  snapshotTakeProblem(): string {
    if (this.started || this.phase !== Phase.Home) return '虚拟机启动或运行中无法创建快照。';
    if (!this.dataDiskExists()) return '先启动一次 Android。在此之前没有可保存的数据。';
    if (!this.dataClean()) {
      return '上次运行不是从 Android 关机的。先启动并在 Android 里关机，再创建快照。';
    }
    return '';
  }

  // Reads the snapshot directories under filesDir/snapshots. A directory
  // whose record or copy is missing is not a snapshot and is left alone.
  refreshSnapshots(): void {
    const context = this.context;
    if (context === undefined) return;
    const root = context.filesDir + '/snapshots';
    const found: SnapshotInfo[] = [];
    let space = 0;
    let ids: string[] = [];
    try {
      ids = fs.listFileSync(root);
    } catch (err) {
      ids = [];
    }
    for (const id of ids) {
      try {
        const dir = `${root}/${id}`;
        const record = JSON.parse(fs.readTextSync(`${dir}/record.json`)) as SnapshotRecord;
        const size = fs.statSync(`${dir}/data.img`).size;
        if (typeof record.name !== 'string' || typeof record.created !== 'number') continue;
        found.push(new SnapshotInfo(id, record.name, record.created, size,
          typeof record.release === 'string' ? record.release : ''));
        space += size;
      } catch (err) {
        hilog.warn(0x0000, 'Ohdroid', 'ignoring an unreadable snapshot %{public}s: %{public}s',
          id, JSON.stringify(err));
      }
    }
    found.sort((a: SnapshotInfo, b: SnapshotInfo) => b.created - a.created);
    this.snapshots = found;
    this.snapshotsSpace = space;
  }

  // A snapshot is a full copy of the data disk: this filesystem has no
  // copy-on-write, so it costs the disk's whole size until it is deleted.
  // The guest stays stopped, so the copy is consistent.
  async takeSnapshot(name: string = ''): Promise<void> {
    if (this.snapshotsBusy) return;
    const context = this.context;
    if (context === undefined) return;
    const problem = this.snapshotTakeProblem();
    if (problem.length > 0) {
      this.snapshotsNote = problem;
      return;
    }
    const wanted = name.trim();
    const nameProblem = snapshotNameProblem(wanted);
    if (nameProblem.length > 0) {
      this.snapshotsNote = nameProblem;
      return;
    }
    const dataPath = context.filesDir + '/' + DATA_IMAGE;
    this.snapshotsBusy = true;
    this.snapshotsNote = '正在复制数据盘…';
    const created = Date.now();
    const id = `${created}`;
    const dir = `${context.filesDir}/snapshots/${id}`;
    try {
      const size = fs.statSync(dataPath).size;
      const free = statfs.getFreeSizeSync(context.filesDir);
      if (free < size + GIB / 4) {
        this.snapshotsNote = `空间不足：快照需要 ${sizeText(size)}，当前只有 ${sizeText(free)}。`;
        return;
      }
      fs.mkdirSync(dir, true);
      await fs.copyFile(dataPath, `${dir}/data.img`);
      const record: SnapshotRecord = {
        name: wanted.length > 0 ? wanted : `快照 ${snapshotStamp(created)}`,
        created: created,
        release: this.provisionedDigest(),
      };
      writeTextFile(`${dir}/record.json`, JSON.stringify(record));
      this.snapshotsNote = '';
      hilog.info(0x0000, 'Ohdroid', 'snapshot %{public}s taken, %{public}d bytes', id, size);
    } catch (err) {
      try {
        fs.rmdirSync(dir);
      } catch (cleanupError) {
        // A partial snapshot may already be gone.
      }
      this.snapshotsNote = `快照失败：${JSON.stringify(err)}`;
      hilog.error(0x0000, 'Ohdroid', 'cannot take a snapshot: %{public}s', JSON.stringify(err));
    } finally {
      this.snapshotsBusy = false;
      this.refreshSnapshots();
    }
  }

  // Restoring writes the copy back over the data disk: the copied file is
  // moved into place, so a failed copy leaves the disk as it was.
  async restoreSnapshot(id: string): Promise<void> {
    if (this.snapshotsBusy) return;
    const context = this.context;
    if (context === undefined) return;
    if (this.started) {
      this.snapshotsNote = '先结束会话，再恢复快照。';
      return;
    }
    const snapshot = this.snapshots.find((item: SnapshotInfo) => item.id === id);
    const dir = `${context.filesDir}/snapshots/${id}`;
    if (snapshot === undefined) {
      this.snapshotsNote = '这个快照已经不在了。';
      this.refreshSnapshots();
      return;
    }
    const current = this.provisionedDigest();
    if (snapshot.release.length > 0 && current.length > 0 && snapshot.release !== current &&
      !this.matchesSnapshotBase(snapshot.release, current)) {
      this.snapshotsNote = '快照属于另一个系统版本，不能恢复到当前设备。';
      return;
    }
    this.snapshotsBusy = true;
    this.snapshotsNote = '正在恢复数据盘…';
    const dataPath = context.filesDir + '/' + DATA_IMAGE;
    const temp = dataPath + '.restore';
    try {
      const free = statfs.getFreeSizeSync(context.filesDir);
      if (free < snapshot.size + GIB / 4) {
        this.snapshotsNote = `空间不足：恢复需要 ${sizeText(snapshot.size)}，当前只有 ${sizeText(free)}。`;
        return;
      }
      await fs.copyFile(`${dir}/data.img`, temp);
      fs.moveFileSync(temp, dataPath, 0);
      this.resetDataUsage();
      this.setDataClean(true);
      this.snapshotNotice = snapshot.name.length > 0
        ? `“${snapshot.name}”已恢复，Android 的数据盘回到创建快照时的状态。`
        : `快照已恢复，Android 的数据盘回到 ${snapshotStamp(snapshot.created)} 的状态。`;
      this.firstBoot = false;
      this.snapshotsNote = '';
      hilog.info(0x0000, 'Ohdroid', 'snapshot %{public}s restored', id);
    } catch (err) {
      try {
        fs.unlinkSync(temp);
      } catch (cleanupError) {
        // No partial copy was left behind.
      }
      this.snapshotsNote = `恢复失败：${JSON.stringify(err)}`;
      hilog.error(0x0000, 'Ohdroid', 'cannot restore a snapshot: %{public}s', JSON.stringify(err));
    } finally {
      this.snapshotsBusy = false;
      this.refreshSnapshots();
    }
  }

  deleteSnapshot(id: string): void {
    const context = this.context;
    if (context === undefined || this.snapshotsBusy) return;
    try {
      fs.rmdirSync(`${context.filesDir}/snapshots/${id}`);
      this.snapshotsNote = '';
    } catch (err) {
      this.snapshotsNote = `删除失败：${JSON.stringify(err)}`;
    }
    this.refreshSnapshots();
  }

  renameSnapshot(id: string, name: string): void {
    const context = this.context;
    if (context === undefined || this.snapshotsBusy) return;
    const trimmed = name.trim();
    if (trimmed.length === 0) {
      this.snapshotsNote = '快照名字不能为空。';
      return;
    }
    const nameProblem = snapshotNameProblem(trimmed);
    if (nameProblem.length > 0) {
      this.snapshotsNote = nameProblem;
      return;
    }
    const dir = `${context.filesDir}/snapshots/${id}`;
    try {
      const record = JSON.parse(fs.readTextSync(`${dir}/record.json`)) as SnapshotRecord;
      record.name = trimmed;
      writeTextFile(`${dir}/record.json`, JSON.stringify(record));
      this.snapshotsNote = '';
    } catch (err) {
      this.snapshotsNote = `改名失败：${JSON.stringify(err)}`;
    }
    this.refreshSnapshots();
  }

  // What the home row says: how many snapshots and the space the copies use.
  snapshotSummary(): string {
    if (this.snapshots.length === 0) return '无';
    return `${this.snapshots.length} 个 · ${sizeText(this.snapshotsSpace)}`;
  }

  // Home's low-space notice, as Andarium shows the condition before Start is
  // pressed. Empty while the next start has room.
  lowSpaceNotice(): string {
    return this.startProblem();
  }

  dismissSnapshotNotice(): void {
    this.snapshotNotice = '';
  }

  backHome(): void {
    if (this.started) return;
    this.phase = Phase.Home;
    this.endKind = EndKind.None;
    this.errorText = '';
    this.autoRestarts = 0;
  }

  // The page is going away: cancel a pending start and let the guest write
  // its storage back before the process ends.
  shutdown(): void {
    this.guestTools.setRunning(false);
    this.generation += 1;
    this.endPolling();
    this.stopAdbBridge();
    if (this.started) {
      terminal.input(InputAction.ReleaseAll, 0, 0);
      terminal.stopGuest();
      this.started = false;
    }
    this.guestWantsLocation = false;
    this.syncHaptics();
    this.syncLocationFeed();
    this.syncMotion();
    this.stopBluetooth();
    this.stopGamepad();
  }

  sendKey(code: number, pressed: boolean): void {
    if (!this.started) return;
    terminal.input(InputAction.Key, code, pressed ? 1 : 0);
  }

  touchGuest(x: number, y: number, kind: TouchKind): void {
    if (!this.started || this.phase !== Phase.Running) return;
    if (kind === TouchKind.Down) {
      terminal.input(InputAction.MotionAbs, x, y);
      terminal.input(InputAction.TouchButton, 0, 1);
    } else if (kind === TouchKind.Move) {
      terminal.input(InputAction.MotionAbs, x, y);
    } else {
      terminal.input(InputAction.TouchButton, 0, 0);
    }
  }

  // The guest follows the window, so the entry warp maps through an extent
  // that must be current: wait until the reported extent has been stable.
  private displaySettled(): boolean {
    return this.extentChangedAt !== 0 && Date.now() - this.extentChangedAt >= DISPLAY_SETTLE_MS;
  }

  // Place the guest cursor on the host pointer when the pointer enters the
  // picture, so the coming relative motion starts from the same place. The
  // guest's cursor position is its own state (display-change recentering,
  // clamping), so the absolute position comes from two reports: an oversized
  // negative delta that the guest clamps at the display origin, then the
  // target divided by the measured post-clamp gain. This runs once per
  // entry, not per sample.
  warpPointerTo(x: number, y: number): void {
    if (!this.started || this.phase !== Phase.Running || !this.displaySettled()) return;
    // One and a half times the longer display side at the low-end gain: the
    // guest clamps the cursor at the origin, so a larger value only costs the
    // wire bytes.
    const clamp = -Math.ceil(Math.max(this.guestWidth, this.guestHeight) * 1.5 / POINTER_LOW_GAIN) - 2;
    const wireX = Math.round(x / POINTER_WARP_GAIN);
    const wireY = Math.round(y / POINTER_WARP_GAIN);
    const clampError = terminal.input(InputAction.Motion, clamp, clamp);
    const warpError = wireX !== 0 || wireY !== 0 ?
      terminal.input(InputAction.Motion, wireX, wireY) : 0;
    hilog.info(0x0000, 'Ohdroid',
      'pointer warp %{public}d,%{public}d wire=%{public}d,%{public}d clamp=%{public}d rc=%{public}d,%{public}d',
      x, y, wireX, wireY, clamp, clampError, warpError);
  }

  // Forward one pointer movement, in guest pixels, to the guest. The wire
  // value divides the guest's rest gain, the lowest point of its acceleration
  // curve: at any speed the guest applies at least that gain, so the cursor
  // never falls behind the host pointer's displacement and reaches every
  // display edge. Fractional wire units carry over between samples so
  // rounding cannot bias the movement either way.
  movePointer(dx: number, dy: number): boolean {
    if (!this.started || this.phase !== Phase.Running || (dx === 0 && dy === 0)) return false;
    const gain = this.moveGain();
    const accX = dx + this.wireFracX;
    const accY = dy + this.wireFracY;
    const wireX = Math.round(accX / gain);
    const wireY = Math.round(accY / gain);
    this.wireFracX = accX - wireX * gain;
    this.wireFracY = accY - wireY * gain;
    if (wireX === 0 && wireY === 0) return false;
    return terminal.input(InputAction.Motion, wireX, wireY) === 0;
  }

  wheel(horizontal: number, vertical: number): void {
    if (!this.started || this.phase !== Phase.Running || (horizontal === 0 && vertical === 0)) return;
    terminal.input(InputAction.Wheel, horizontal, vertical);
  }

  private moveGain(): number {
    if (this.pointerGainValue <= 0) {
      const override = terminal.getenvNumber('OHDROID_POINTER_GAIN');
      this.pointerGainValue = override > 0 && override < 16 ? override : POINTER_MOVE_GAIN;
      hilog.info(0x0000, 'Ohdroid', 'pointer gain %{public}d/1000', Math.round(this.pointerGainValue * 1000));
    }
    return this.pointerGainValue;
  }

  mouseButton(button: number, pressed: boolean): void {
    if (!this.started || this.phase !== Phase.Running) return;
    terminal.input(InputAction.Button, button, pressed ? 1 : 0);
  }

  openConsole(): void {
    this.consoleVisible = true;
    this.consoleText = this.buffer;
  }

  closeConsole(): void {
    this.consoleVisible = false;
  }

  clearConsole(): void {
    this.buffer = '';
    this.consoleText = '';
  }

  setVcpus(value: number): void {
    this.vcpus = clamp(value, 1, 16);
    this.store.put('vcpus', this.vcpus);
  }

  setMemoryGiB(value: number): void {
    this.memoryGiB = clamp(value, 2, 8);
    this.store.put('memory_gib', this.memoryGiB);
  }

  setDataGiB(value: number): void {
    const rounded = Math.round(value / 4) * 4;
    this.dataGiB = clamp(rounded, Math.max(4, this.dataCapacityGiB), 128);
    this.store.put('data_gib', this.dataGiB);
  }

  // A path inside the App sandbox where a picked file is staged for adb.
  storageSummary(): string {
    if (this.dataCapacityGiB === 0) return `首次启动创建 ${this.dataGiB} GiB 数据盘`;
    if (this.dataUsedBytes < 0) return `数据盘 ${this.dataCapacityGiB} GiB`;
    const used = this.dataUsedBytes >= GIB ? `${(this.dataUsedBytes / GIB).toFixed(1)} GiB`
      : `${Math.ceil(this.dataUsedBytes / (1024 * 1024))} MiB`;
    return `已用 ${used} / ${this.dataCapacityGiB} GiB`;
  }

  plannedGrowth(): string {
    if (this.dataCapacityGiB === 0 || this.dataGiB <= this.dataCapacityGiB) return '';
    return `下次启动扩容至 ${this.dataGiB} GiB`;
  }

  storageUsagePercent(): number {
    if (this.dataCapacityGiB === 0 || this.dataUsedBytes < 0) return 0;
    return clamp(100 * this.dataUsedBytes / (this.dataCapacityGiB * GIB), 0, 100);
  }

  private refreshDataCapacity(): void {
    const context = this.context;
    if (context === undefined) return;
    try {
      this.dataCapacityGiB = Math.ceil(fs.statSync(context.filesDir + '/' + DATA_IMAGE).size / GIB);
      if (this.dataGiB < this.dataCapacityGiB) this.setDataGiB(this.dataCapacityGiB);
    } catch (err) {
      this.dataCapacityGiB = 0;
    }
  }

  private resetDataUsage(): void {
    this.refreshDataCapacity();
    this.dataUsedBytes = -1;
    this.store.put('data_used_bytes', -1);
  }

  private async sampleDataUsage(): Promise<void> {
    const now = Date.now();
    if (this.phase !== Phase.Running || now - this.dataUsageSampledAt < 30000) return;
    this.dataUsageSampledAt = now;
    const generation = this.generation;
    try {
      const output = await terminal.adbShell('df -k /data');
      if (generation !== this.generation || this.phase !== Phase.Running) return;
      for (const line of output.split('\n')) {
        const fields = line.trim().split(/\s+/);
        // Android can display an alias mount (such as /data/user/0) for this
        // filesystem. The path passed to df already selects the single row.
        if (fields.length < 6 || !Number.isFinite(Number(fields[1]))) continue;
        const usedKiB = Number(fields[2]);
        if (!Number.isFinite(usedKiB) || usedKiB < 0) continue;
        this.dataUsedBytes = usedKiB * 1024;
        this.store.put('data_used_bytes', this.dataUsedBytes);
        return;
      }
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot read Android storage size: %{public}s', JSON.stringify(err));
    }
  }

  // The Developer toggle: opens the listener that hands LAN adb clients to
  // the guest's adbd, or closes it and the connections it made.
  async setAdbOverNetwork(on: boolean): Promise<void> {
    if (this.adbBusy) return;
    this.adbBusy = true;
    this.adbNote = '';
    try {
      if (on) {
        const code: number = terminal.adbBridgeStart();
        if (code !== 0) {
          this.adbOn = false;
          this.adbAddress = '';
          this.adbNote = `无法监听 5555 端口（${code}）`;
          return;
        }
        this.adbOn = true;
        this.adbAddress = await this.localAddress();
        if (this.adbAddress.length === 0) {
          this.adbNote = '设备还没有局域网地址；本机应用可连接 127.0.0.1:5555';
        }
      } else {
        terminal.adbBridgeStop();
        this.adbOn = false;
        this.adbAddress = '';
      }
    } finally {
      this.adbBusy = false;
    }
  }

  stopAdbBridge(): void {
    if (!this.adbOn) return;
    terminal.adbBridgeStop();
    this.adbOn = false;
    this.adbAddress = '';
    this.adbNote = '';
  }

  private async localAddress(): Promise<string> {
    try {
      const net = await connection.getDefaultNet();
      if (net.netId === 0) return '';
      const properties = await connection.getConnectionProperties(net);
      for (const link of properties.linkAddresses) {
        const address = link.address.address;
        if (address.includes(':') || address.startsWith('127.') || address.startsWith('169.254.')) continue;
        return address;
      }
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot read the network address: %{public}s', JSON.stringify(err));
    }
    return '';
  }

  setHaptics(on: boolean): void {
    this.hapticsOn = on;
    this.store.put('haptics_on', on);
    this.syncHaptics();
  }

  setRootEnabled(on: boolean): void {
    this.rootEnabled = on;
    this.store.put('root_enabled', on);
  }

  setDeviceCapability(capability: DeviceCapability, enabled: boolean): void {
    switch (capability) {
      case DeviceCapability.Location:
        this.locationOn = enabled;
        this.store.put('location_on', enabled);
        this.refreshLocationNote();
        this.syncLocationFeed();
        break;
      case DeviceCapability.Microphone:
        this.microphoneOn = enabled;
        this.store.put('microphone_on', enabled);
        break;
      case DeviceCapability.Camera:
        this.cameraOn = enabled;
        this.store.put('camera_on', enabled);
        break;
      case DeviceCapability.Bluetooth:
        this.bluetoothOn = enabled;
        this.store.put('bluetooth_on', enabled);
        break;
    }
    if (enabled) this.requestDevicePermission(capability, false);
  }

  private devicePermissions(capability: DeviceCapability): Permissions[] {
    switch (capability) {
      case DeviceCapability.Location: return [APPROXIMATE_LOCATION_PERMISSION, LOCATION_PERMISSION];
      case DeviceCapability.Microphone: return [MICROPHONE_PERMISSION];
      case DeviceCapability.Camera: return [CAMERA_PERMISSION];
      case DeviceCapability.Bluetooth: return [BLUETOOTH_PERMISSION];
    }
  }

  private refreshLocationNote(): void {
    this.locationNote = this.locationOn && this.locationPermissionGranted && !this.locationPrecise
      ? '只授予了大致的定位精度' : '';
  }

  private refreshDevicePermissions(): void {
    this.cameraPermissionGranted = this.hasPermission(CAMERA_PERMISSION);
    this.microphonePermissionGranted = this.hasPermission(MICROPHONE_PERMISSION);
    this.bluetoothPermissionGranted = this.hasPermission(BLUETOOTH_PERMISSION);
    this.locationPrecise = this.hasPermission(LOCATION_PERMISSION);
    this.locationPermissionGranted = this.locationPrecise || this.hasPermission(APPROXIMATE_LOCATION_PERMISSION);
    this.refreshLocationNote();
  }

  async requestDevicePermission(capability: DeviceCapability, offerSettings: boolean): Promise<void> {
    const context = this.context;
    if (context === undefined || this.devicePermissionBusy) return;
    const permissions = this.devicePermissions(capability);
    if (permissions.some((permission: Permissions): boolean => this.hasPermission(permission))) return;
    this.devicePermissionBusy = true;
    try {
      const manager = abilityAccessCtrl.createAtManager();
      await manager.requestPermissionsFromUser(context, permissions);
      // Ask the OS recovery dialog only from the explicit authorization button.
      if (offerSettings && !permissions.some((permission: Permissions): boolean => this.hasPermission(permission))) {
        await manager.requestPermissionOnSetting(context, permissions);
      }
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot request device access: %{public}s', JSON.stringify(err));
    } finally {
      this.refreshDevicePermissions();
      this.syncLocationFeed();
      this.devicePermissionBusy = false;
    }
  }

  dismissCameraNotice(): void {
    this.cameraNotice = '';
  }

  private refreshCameraNotice(): void {
    if (this.phase !== Phase.Running || ++this.cameraNoticeTick < 6) return;
    this.cameraNoticeTick = 0;
    const state = terminal.getCameraState() as CameraNoticeState;
    if (state === this.cameraNoticeState) return;
    this.cameraNoticeState = state;
    if (state === CameraNoticeState.BlockedInUse) {
      this.cameraNotice = this.cameraRequestedAtStart
        ? 'Whdroid 没有系统相机权限。请授权后重新启动 Android。'
        : 'Whdroid 的相机已关闭。请在首页开启相机后重新启动 Android。';
    } else if (state === CameraNoticeState.Interrupted) {
      this.cameraNotice = '本机相机暂时无法采集。请检查系统权限或关闭正在使用相机的应用。';
    } else {
      this.cameraNotice = '';
    }
  }

  // The statistics pill and its readings; a fresh switch starts the one
  // second window from now.
  setStats(on: boolean): void {
    this.statsOn = on;
    this.store.put('stats_on', on);
    this.statsFramesBase = -1;
    this.statsLastAt = 0;
    if (!on) {
      this.statsCpu = -1;
      this.statsFps = -1;
      this.statsMemoryUsed = 0;
      this.statsMemoryTotal = 0;
    }
  }

  // "CPU 42% · 内存 2.1 / 6.0 GB · 58 fps", a dash before a reading exists.
  statsText(): string {
    const cpu = this.statsCpu >= 0 ? `${this.statsCpu}%` : '–';
    const fps = this.statsFps >= 0 ? `${this.statsFps} fps` : '–';
    const memory = this.statsMemoryTotal > 0 ?
      `${sizeText(this.statsMemoryUsed)} / ${sizeText(this.statsMemoryTotal)}` : '–';
    return `CPU ${cpu} · 内存 ${memory} · ${fps}`;
  }

  // One reading a second while the pill shows: the worker's presented-frame
  // counter over the window, the app process's CPU, and the guest's own
  // memory from its meminfo. The guest poll does not start a second one
  // before it returns.
  private sampleStats(): void {
    const now = Date.now();
    if (this.statsLastAt === 0) {
      this.statsLastAt = now;
      this.statsFramesBase = terminal.presentedFrames();
      return;
    }
    const elapsed = now - this.statsLastAt;
    if (elapsed < 1000) return;
    const frames = terminal.presentedFrames();
    this.statsFps = this.statsFramesBase >= 0 ?
      Math.round((frames - this.statsFramesBase) * 1000 / elapsed) : -1;
    this.statsFramesBase = frames;
    this.statsLastAt = now;
    try {
      const threads = hidebug.getAppThreadCpuUsage();
      let total = 0;
      for (let index = 0; index < threads.length; ++index) total += threads[index].cpuUsage;
      // HiDebug reports ratios. A thread using half a core contributes 0.5.
      this.statsCpu = Math.round(total * 100);
    } catch (err) {
      this.statsCpu = -1;
    }
    if (this.statsMemoryBusy || !this.started) return;
    this.statsMemoryBusy = true;
    terminal.adbShell('cat /proc/meminfo').then((text: string) => {
      this.statsMemoryBusy = false;
      const total = /MemTotal:\s+(\d+)\s+kB/.exec(text);
      const available = /MemAvailable:\s+(\d+)\s+kB/.exec(text);
      if (total !== null && available !== null) {
        this.statsMemoryTotal = Number(total[1]) * 1024;
        this.statsMemoryUsed = this.statsMemoryTotal - Number(available[1]) * 1024;
      }
    }).catch((err: Error) => {
      this.statsMemoryBusy = false;
    });
  }

  // Called by the page: the guest's vibrator plays only while the App is in
  // front, as Andarium's session does.
  setForeground(on: boolean): void {
    this.foreground = on;
    if (on) this.refreshDevicePermissions();
    this.syncHaptics();
    this.syncLocationFeed();
    this.syncMotion();
  }

  // A device without a motor is told so and holds no channel, as Andarium's
  // Haptics row disappears where the device has no actuator. The query needs
  // API 19; an older system cannot tell, and the switch tries anyway.
  private queryHapticsAvailable(): boolean {
    try {
      return vibrator.getVibratorInfoSync().length > 0;
    } catch (err) {
      return true;
    }
  }

  private syncHaptics(): void {
    const wanted = this.hapticsOn && this.hapticsAvailable && this.foreground && this.started &&
      (this.phase === Phase.Booting || this.phase === Phase.Running);
    if (wanted && !this.hapticsActive) {
      terminal.hapticsStart((frame: string) => this.onHapticsFrame(frame));
      this.hapticsActive = true;
    } else if (!wanted && this.hapticsActive) {
      terminal.hapticsStop();
      this.hapticsActive = false;
      vibrator.stopVibration().catch(() => {});
    }
  }

  private onHapticsFrame(json: string): void {
    try {
      const frame = JSON.parse(json) as HapticsFrame;
      if (frame.kind === 3) {
        vibrator.stopVibration().catch(() => {});
      } else if (frame.kind === 1) {
        const duration = Math.max(1, Math.round(frame.duration ?? 0));
        vibrator.startVibration({ type: 'time', duration: duration },
          { id: 0, deviceId: -1, usage: 'unknown' }).catch((err: Error) => {
          hilog.debug(0x0000, 'Ohdroid', 'vibrator start: %{public}s', JSON.stringify(err));
        });
      }
      // INTENSITY has no amplitude control on a time vibration.
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot read a haptics frame: %{public}s', JSON.stringify(err));
    }
  }

  private hasPermission(permission: Permissions): boolean {
    try {
      const info = bundleManager.getBundleInfoForSelfSync(
        bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_APPLICATION);
      const manager = abilityAccessCtrl.createAtManager();
      return manager.checkAccessTokenSync(info.appInfo.accessTokenId, permission) ===
        abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED;
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot read permission %{public}s: %{public}s', permission, JSON.stringify(err));
      return false;
    }
  }

  private syncLocationFeed(): void {
    const wanted = this.locationOn && this.locationPermissionGranted && this.guestWantsLocation && this.foreground &&
      this.started && (this.phase === Phase.Booting || this.phase === Phase.Running);
    if (wanted)
      this.startLocationFeed();
    else
      this.stopLocationFeed();
  }

  private startLocationFeed(): void {
    if (this.locationFeedActive) return;
    const request: geoLocationManager.ContinuousLocationRequest = {
      interval: 1,
      locationScenario: geoLocationManager.UserActivityScenario.NAVIGATION,
    };
    this.locationFixSeen = false;
    this.locationCallback = (location: geoLocationManager.Location): void => {
      if (!this.locationFixSeen) {
        this.locationFixSeen = true;
        hilog.info(0x0000, 'Ohdroid', 'location fix received');
      }
      const unknown = (value: number | undefined): number => value === undefined ? NaN : value;
      terminal.gnssReport(location.latitude, location.longitude, unknown(location.altitude),
        unknown(location.accuracy), unknown(location.altitudeAccuracy),
        unknown(location.speed), unknown(location.direction),
        location.timeStamp > 0 ? location.timeStamp : Date.now(), !this.locationPrecise);
    };
    try {
      geoLocationManager.on('locationChange', request, this.locationCallback);
      this.locationFeedActive = true;
      hilog.info(0x0000, 'Ohdroid', 'location feed started');
    } catch (err) {
      this.locationCallback = undefined;
      this.locationNote = '无法开始定位：' + (err instanceof Error ? err.message : String(err));
      hilog.warn(0x0000, 'Ohdroid', 'cannot start location: %{public}s', JSON.stringify(err));
    }
  }

  private stopLocationFeed(): void {
    if (!this.locationFeedActive) return;
    if (this.locationCallback !== undefined) {
      try {
        geoLocationManager.off('locationChange', this.locationCallback);
      } catch (err) {
        hilog.warn(0x0000, 'Ohdroid', 'cannot stop location: %{public}s', JSON.stringify(err));
      }
    }
    this.locationCallback = undefined;
    this.locationFeedActive = false;
    terminal.gnssClear();
    hilog.info(0x0000, 'Ohdroid', 'location feed stopped');
  }

  // The guest's motion HAL says which sensors applications use and at which
  // period; the App reads only those, while the session is in front. There is
  // no switch, as Andarium supplies them whenever a session is in front and
  // Android's own settings decide everything past the HAL.
  private syncMotion(): void {
    const wanted = this.started && this.foreground;
    if (wanted && !this.motionActive) {
      try {
        terminal.motionStart((demand: string) => this.onMotionDemand(demand));
        this.motionActive = true;
      } catch (err) {
        hilog.warn(0x0000, 'Ohdroid', 'cannot start motion: %{public}s', JSON.stringify(err));
      }
    } else if (!wanted && this.motionActive) {
      terminal.motionStop();
      this.motionActive = false;
      this.dropSensors();
    }
  }

  private onMotionDemand(text: string): void {
    try {
      const demand = JSON.parse(text) as MotionDemand;
      this.accelDemandUs = (demand.mask & 1) !== 0 ? clampPeriod(demand.accelUs) : 0;
      this.gyroDemandUs = (demand.mask & 2) !== 0 ? clampPeriod(demand.gyroUs) : 0;
      this.syncAccelerometer();
      this.syncGyroscope();
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot read the motion demand: %{public}s',
        JSON.stringify(err));
    }
  }

  private syncAccelerometer(): void {
    const interval = this.accelDemandUs * 1000;
    if (this.accelDemandUs === 0) {
      if (this.accelSubscribed) {
        sensor.off(sensor.SensorId.ACCELEROMETER);
        this.accelSubscribed = false;
        this.accelIntervalNs = 0;
      }
      return;
    }
    if (this.accelSubscribed && interval === this.accelIntervalNs) return;
    if (this.accelSubscribed)
      sensor.off(sensor.SensorId.ACCELEROMETER);
    try {
      sensor.on(sensor.SensorId.ACCELEROMETER, (data: sensor.AccelerometerResponse): void => {
        terminal.motionSample(1, data.x, data.y, data.z);
      }, { interval: interval });
      this.accelSubscribed = true;
      this.accelIntervalNs = interval;
    } catch (err) {
      this.accelSubscribed = false;
      this.accelIntervalNs = 0;
      hilog.warn(0x0000, 'Ohdroid', 'cannot read the accelerometer: %{public}s',
        JSON.stringify(err));
    }
  }

  private syncGyroscope(): void {
    const interval = this.gyroDemandUs * 1000;
    if (this.gyroDemandUs === 0) {
      if (this.gyroSubscribed) {
        sensor.off(sensor.SensorId.GYROSCOPE);
        this.gyroSubscribed = false;
        this.gyroIntervalNs = 0;
      }
      return;
    }
    if (this.gyroSubscribed && interval === this.gyroIntervalNs) return;
    if (this.gyroSubscribed)
      sensor.off(sensor.SensorId.GYROSCOPE);
    try {
      sensor.on(sensor.SensorId.GYROSCOPE, (data: sensor.GyroscopeResponse): void => {
        terminal.motionSample(4, data.x, data.y, data.z);
      }, { interval: interval });
      this.gyroSubscribed = true;
      this.gyroIntervalNs = interval;
    } catch (err) {
      this.gyroSubscribed = false;
      this.gyroIntervalNs = 0;
      hilog.warn(0x0000, 'Ohdroid', 'cannot read the gyroscope: %{public}s',
        JSON.stringify(err));
    }
  }

  private dropSensors(): void {
    if (this.accelSubscribed) {
      sensor.off(sensor.SensorId.ACCELEROMETER);
      this.accelSubscribed = false;
    }
    if (this.gyroSubscribed) {
      sensor.off(sensor.SensorId.GYROSCOPE);
      this.gyroSubscribed = false;
    }
    this.accelIntervalNs = 0;
    this.gyroIntervalNs = 0;
    this.accelDemandUs = 0;
    this.gyroDemandUs = 0;
  }

  // Android's Bluetooth HAL holds one stream to the App, which is the LE
  // controller; the page's HCI controller answers the stack. The stream runs
  // for the whole session: the stack may scan while the App is not in front.
  private startBluetooth(): void {
    if (this.bluetoothStreaming) return;
    if (this.bluetooth === undefined)
      this.bluetooth = new BluetoothController();
    terminal.bluetoothSetAccess(true);
    try {
      terminal.bluetoothStart((frame: string) => this.bluetooth?.handleFrame(frame));
      this.bluetoothStreaming = true;
    } catch (err) {
      terminal.bluetoothSetAccess(false);
      hilog.warn(0x0000, 'Ohdroid', 'cannot start bluetooth: %{public}s', JSON.stringify(err));
    }
  }

  private stopBluetooth(): void {
    if (!this.bluetoothStreaming) return;
    terminal.bluetoothStop();
    terminal.bluetoothSetAccess(false);
    this.bluetoothStreaming = false;
    this.bluetooth?.closed();
  }

  // The host's game controllers reach the guest's uhid relay; the bridge
  // follows the Game Controller Kit and reads them while the session runs.
  private startGamepad(): void {
    if (this.gamepadStreaming) return;
    try {
      terminal.gamepadStart((event: string) => {
        hilog.info(0x0000, 'Ohdroid', 'gamepad %{public}s', event);
      });
      this.gamepadStreaming = true;
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot start gamepad: %{public}s', JSON.stringify(err));
    }
  }

  private stopGamepad(): void {
    if (!this.gamepadStreaming) return;
    terminal.gamepadStop();
    this.gamepadStreaming = false;
  }

  reportText(): string {
    const kind = this.endKind === EndKind.StoppedByUser ? 'stopped from the app'
      : this.endKind === EndKind.ShutDown ? 'powered off'
        : this.endKind === EndKind.Restart ? 'restarting from the guest' : 'failed';
    const shown = this.logicalExtent();
    const lines = [
      `Whdroid ${this.versionName()} · ${deviceInfo.productModel}`,
      `LineageOS 24 r39 · Android 17 · arm64 · ${this.vcpus} vCPU · ${this.memoryGiB} GiB · ` +
        `${this.dataGiB} GiB disk · ${shown[0]}x${shown[1]}`,
      `${this.elapsed}s · ${kind}`,
      `worker errno=${this.workerError} entry=${this.workerEntry} shutdown=${this.shutdownCode} stage=${this.workerStage}`,
    ];
    return lines.join('\n');
  }

  private versionName(): string {
    try {
      const info = bundleManager.getBundleInfoForSelfSync(
        bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT);
      return info.versionName;
    } catch (err) {
      return '1.0.0';
    }
  }

  private async waitForSurface(milliseconds: number): Promise<boolean> {
    const deadline = Date.now() + milliseconds;
    while (!this.surfaceReady() && Date.now() < deadline) {
      await new Promise<void>((resolve) => setTimeout(resolve, 50));
    }
    return this.surfaceReady();
  }

  private tick(): void {
    if (this.phase === Phase.Booting && this.bootStage === 0) {
      const progress = terminal.provisionProgress();
      if (progress !== this.provision) this.provision = progress;
    }
    if ((this.phase === Phase.Booting || this.phase === Phase.Running) && this.startedAt > 0) {
      const seconds = Math.floor((Date.now() - this.startedAt) / 1000);
      if (seconds !== this.elapsed) this.elapsed = seconds;
      if (this.phase === Phase.Booting && !this.slowStart &&
        this.elapsed >= (this.firstBoot ? SLOW_FIRST_START_SECONDS : SLOW_START_SECONDS)) {
        this.slowStart = true;
      }
    }
    if (!this.started) return;
    const result = terminal.read();
    if (result.bytes.byteLength > 0) this.consume(result.bytes);
    if (result.exited) {
      this.finish(result.error, result.entry, result.shutdown, result.stage);
      return;
    }
    this.present();
    this.flushDisplayResize();
    this.pollDisplayExtent();
    this.refreshCameraNotice();
    this.sampleDataUsage();
    if (this.statsOn) this.sampleStats();
  }

  // A stable surface extent becomes the requested guest scanout. The worker
  // forwards it to the virtio-gpu device, which announces a preferred mode;
  // the guest switches on its own and the new extent comes back in the
  // presented frames.
  private flushDisplayResize(): void {
    if (!this.started || this.phase !== Phase.Running) return;
    const panel = this.panelExtent(this.surfaceWidth, this.surfaceHeight);
    const width = panel[0];
    const height = panel[1];
    if (width < 64 || height < 64) return;
    const reached = this.guestWidth === this.resizeRequestedWidth &&
      this.guestHeight === this.resizeRequestedHeight;
    if (reached) {
      this.resizeReconnectTried = false;
    } else if (width === this.resizeRequestedWidth && height === this.resizeRequestedHeight &&
      this.resizeRequestedWidth > 0 && !this.resizeReconnectTried &&
      Date.now() - this.resizeRequestedAt > 2000) {
      // drm_hwcomposer may only pick a mode on connector connect; the worker
      // can cycle the connector for this retry.
      this.resizeReconnectTried = true;
      this.resizeRequestedAt = Date.now();
      const retried = terminal.resizeDisplay(this.resizeRequestedWidth, this.resizeRequestedHeight, true);
      hilog.info(0x0000, 'Ohdroid', 'guest display reconnect request result=%{public}d', retried);
    }
    if (width === this.resizeRequestedWidth && height === this.resizeRequestedHeight) return;
    if (width !== this.resizeTargetWidth || height !== this.resizeTargetHeight) {
      this.resizeTargetWidth = width;
      this.resizeTargetHeight = height;
      this.resizeTargetAt = Date.now();
      return;
    }
    if (Date.now() - this.resizeTargetAt < DISPLAY_SETTLE_MS) return;
    const result = terminal.resizeDisplay(width, height, false);
    if (result === 0) {
      this.resizeRequestedWidth = width;
      this.resizeRequestedHeight = height;
      this.resizeRequestedAt = Date.now();
      this.resizeReconnectTried = false;
      hilog.info(0x0000, 'Ohdroid', 'guest display resize requested %{public}dx%{public}d', width, height);
    } else if (result !== -11) {
      hilog.warn(0x0000, 'Ohdroid', 'guest display resize failed errno=%{public}d', -result);
    }
  }

  private pollDisplayExtent(): void {
    if (++this.extentPollTick < DISPLAY_POLL_TICKS) return;
    this.extentPollTick = 0;
    const packed = terminal.displayExtent();
    const width = Math.floor(packed / 65536);
    const height = packed % 65536;
    if (width <= 0 || height <= 0 || (width === this.guestWidth && height === this.guestHeight)) return;
    hilog.info(0x0000, 'Ohdroid', 'guest display extent %{public}dx%{public}d', width, height);
    this.guestWidth = width;
    this.guestHeight = height;
    this.extentChangedAt = Date.now();
  }

  private present(): void {
    if (this.surfaceId === '' || this.surfaceWidth <= 0 || this.surfaceHeight <= 0) return;
    const result = terminal.present(BigInt(this.surfaceId), this.surfaceWidth, this.surfaceHeight,
      this.presentRotation(), this.repaint);
    if (result === 0) {
      this.repaint = false;
      this.presentError = 0;
      if (!this.frameShown) {
        this.frameShown = true;
        hilog.info(0x0000, 'Ohdroid', 'first guest frame presented');
      }
      // The boot screen stays over the guest until Android says it booted,
      // as Andarium's does; the frame is already visible behind its dim.
      if (this.phase === Phase.Booting && this.bootCompleted) this.finishBoot();
    } else if (result !== -11 && result !== this.presentError) {
      this.presentError = result;
      this.repaint = true;
      hilog.warn(0x0000, 'Ohdroid', 'desktop present error=%{public}d', result);
    }
  }

  // Apply the saved Android density after boot. The window supplies the
  // pixel extent independently, so density controls the logical UI size.
  private async applyGuestDensity(): Promise<void> {
    const choice = this.currentResolution();
    if (choice === undefined || !this.started) return;
    if (this.densityApplied === choice.dpi) return;
    const generation = this.generation;
    for (let attempt = 0; attempt < 30; ++attempt) {
      if (this.generation !== generation || !this.started) return;
      try {
        await terminal.adbShell(`wm density ${choice.dpi}`);
        this.densityApplied = choice.dpi;
        hilog.info(0x0000, 'Ohdroid', 'guest density %{public}d dpi', choice.dpi);
        return;
      } catch (err) {
        await new Promise<void>((resolve) => {
          setTimeout(() => resolve(), 2000);
        });
      }
    }
    hilog.warn(0x0000, 'Ohdroid', 'cannot set the guest density');
  }

  private finishBoot(): void {
    this.phase = Phase.Running;
    this.autoRestarts = 0;
    this.guestTools.setRunning(true);
    this.refreshDataCapacity();
    this.bootStage = 4;
    this.slowStart = false;
    this.syncHaptics();
    hilog.info(0x0000, 'Ohdroid', 'android boot completed');
    // One-time WeChat-focused tuning: turn off Android animations so touches
    // and page transitions do not spend frames on the interpreter.
    terminal.adbShell(
      'if [ ! -f /data/local/tmp/.ohdroid-wx-tuned ]; then ' +
      'settings put global window_animation_scale 0; ' +
      'settings put global transition_animation_scale 0; ' +
      'settings put global animator_duration_scale 0; ' +
      'touch /data/local/tmp/.ohdroid-wx-tuned; fi').catch((err: Error) => {
      hilog.warn(0x0000, 'Ohdroid', 'guest tuning skipped: %{public}s', JSON.stringify(err));
    });
  }

  private finish(error: number, entry: number, shutdown: number, stage: string = ''): void {
    this.guestTools.setRunning(false);
    this.stopAdbBridge();
    this.started = false;
    this.guestWantsLocation = false;
    this.syncHaptics();
    this.syncLocationFeed();
    this.syncMotion();
    this.stopBluetooth();
    this.stopGamepad();
    this.frameShown = false;
    this.bootCompleted = false;
    this.slowStart = false;
    this.stopping = false;
    this.workerError = error;
    this.workerEntry = entry;
    this.workerStage = stage;
    this.shutdownCode = shutdown;
    if (this.stopRequested) {
      this.endKind = EndKind.StoppedByUser;
    } else if (shutdown === 3) {
      this.endKind = EndKind.Restart;
      hilog.info(0x0000, 'Ohdroid', 'android guest requested a restart');
    } else if (error !== 0 || entry !== 0) {
      this.endKind = EndKind.Failed;
      this.errorText = `worker errno=${error} entry=${entry} shutdown=${shutdown} stage=${stage}`;
      hilog.error(0x0000, 'Ohdroid', 'android session ended errno=%{public}d entry=%{public}d',
        error, entry);
    } else if (shutdown === 1) {
      this.endKind = EndKind.ShutDown;
    } else {
      this.endKind = EndKind.StoppedByUser;
    }
    // Only a guest that powered itself off leaves a disk a snapshot may copy.
    this.setDataClean(this.endKind === EndKind.ShutDown);
    this.refreshDataCapacity();
    this.phase = Phase.Ended;
    this.stopRequested = false;
    if (this.endKind === EndKind.Restart) this.scheduleRestart();
  }

  // A guest reboot is a normal Magisk setup step, not a failure: bring the VM
  // back after a short pause. A boot loop stops after GUEST_RESTART_LIMIT
  // automatic restarts so the end screen can report it.
  private scheduleRestart(): void {
    if (this.autoRestarts >= GUEST_RESTART_LIMIT) {
      hilog.warn(0x0000, 'Ohdroid', 'guest restarted %{public}d times, stopping automatic restarts',
        this.autoRestarts);
      this.endKind = EndKind.Failed;
      this.errorText = 'Android 连续重启次数过多，已停止自动重启。';
      return;
    }
    this.autoRestarts += 1;
    const generation = this.generation;
    setTimeout(() => {
      if (generation !== this.generation || this.phase !== Phase.Ended ||
        this.endKind !== EndKind.Restart) return;
      this.restart();
    }, GUEST_RESTART_DELAY_MS);
  }

  private fail(message: string): void {
    this.guestTools.setRunning(false);
    this.stopAdbBridge();
    this.phase = Phase.Ended;
    this.endKind = EndKind.Failed;
    this.errorText = message;
    this.started = false;
    this.guestWantsLocation = false;
    this.syncHaptics();
    this.syncLocationFeed();
    this.syncMotion();
    this.stopBluetooth();
    this.stopGamepad();
    hilog.error(0x0000, 'Ohdroid', 'boot failed: %{public}s', message);
  }

  private consume(bytes: ArrayBuffer): void {
    if (bytes.byteLength === 0) return;
    try {
      const text = util.TextDecoder.create('utf-8', { ignoreBOM: true })
        .decodeToString(new Uint8Array(bytes));
      this.mirror(text);
      // Test the whole read before keeping only the tail: one large read can
      // hold boot_completed well before the last 4096 characters.
      const stageText = this.stageTail + text;
      this.stageTail = stageText.slice(-4096);
      if (this.phase === Phase.Booting) {
        if (this.bootStage < 2 && this.kernelPattern.test(stageText)) this.bootStage = 2;
        if (this.bootStage < 3 && this.androidPattern.test(stageText)) this.bootStage = 3;
        if (!this.bootCompleted && this.bootCompletedPattern.test(stageText)) {
          this.bootCompleted = true;
          hilog.info(0x0000, 'Ohdroid', 'guest reports boot completed');
          this.applyGuestDensity();
          // First-boot APK provisioning runs once the guest services are up.
          this.provisioner.ensure(this.rootEnabled).catch((err: Object) => {
            hilog.warn(0x0000, 'OhdroidProvision', 'provisioning: %{public}s',
              err instanceof Error ? err.message : String(err));
          });
          // The frame may come after the report; present() finishes then.
          if (this.frameShown) this.finishBoot();
        }
      }
      this.appendConsole(text);
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'cannot decode console output: %{public}s', JSON.stringify(err));
    }
  }

  private appendConsole(text: string): void {
    if (text.length === 0) return;
    this.buffer += text;
    if (this.buffer.length > MAX_LOG_CHARS) {
      this.buffer = this.buffer.slice(this.buffer.length - MAX_LOG_CHARS);
    }
    if (this.consoleVisible) this.consoleText = this.buffer;
    this.saveBootLog();
  }

  private mirror(text: string): void {
    const combined = this.mirrorTail + text;
    let start = 0;
    while (true) {
      const end = combined.indexOf('\n', start);
      if (end < 0) break;
      this.mirrorLine(combined.substring(start, end));
      start = end + 1;
    }
    this.mirrorTail = combined.substring(start);
    if (this.mirrorTail.length > 4096) {
      this.mirrorTail = this.mirrorTail.substring(this.mirrorTail.length - 4096);
    }
  }

  private mirrorLine(line: string): void {
    if (line.length === 0) return;
    const context = this.mirrorContext;
    context.push(line.length > 500 ? line.substring(0, 500) : line);
    if (context.length > 24) context.shift();
    if (!this.mirrorPattern.test(line)) return;
    if (this.mirrorHardPattern.test(line)) {
      hilog.info(0x0000, 'OhdroidConsole', '--- context ---');
      for (const entry of context) {
        hilog.info(0x0000, 'OhdroidConsole', '%{public}s', entry);
      }
    }
    const text = line.length > 900 ? line.substring(0, 900) : line;
    hilog.info(0x0000, 'OhdroidConsole', '%{public}s', text);
  }
}
