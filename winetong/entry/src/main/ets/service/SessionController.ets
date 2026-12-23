// Session controller for WineTong: owns the Wine session lifecycle (download
// authorization, start, output scan, phase tracking) and the control-relay
// frames, so launcher pages only consume this controller. The native bindings
// come from libwinetong_session.so (see
// winetong/entry/src/main/cpp/types/libwinetong_session/Index.d.ts).
//
// This class is the facade of a small decomposition: GuestConsoleCapture
// (report window + bounded guest log tail + console markers),
// InstanceRegistry (accepted-instance ring + pending launch names) and
// DownloadGrant (drive Z grant fd, z_uri persistence, hostfs probe) hold the
// mechanics, while every field the pages watch (phase, launchReply*,
// taskReply*, instances, ...) stays a first-layer field on this class and is
// assigned here, at the call positions of the statements it replaced.
import { common } from '@kit.AbilityKit';
import { util } from '@kit.ArkTS';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import session from 'libwinetong_session.so';
import { GuestConsoleCapture, forwardSlice, matchWineReport,
  MARKER_DESKTOP_STARTING, MARKER_HOSTFS_IO_COMPLETE, MARKER_HOSTFS_MOUNT_FAILED,
  MARKER_LINUX_READY, MARKER_PE32PLUS_PE32_IO_OK, MARKER_READY,
  MARKER_SESSION_ENDED, MARKER_WESTON_READY } from './GuestConsoleCapture';
import { InstanceRegistry, LaunchedInstance } from './InstanceRegistry';
import { DownloadGrant } from './DownloadGrant';
import { SessionDiagnostics, SessionDiagLaunch, hostHasFeature } from './SessionDiagnostics';
import { landscapeDesktopSize } from './DesktopGeometry';
import { DX_ENGINE_AUTO, DX_ENGINE_DXVK, DX_ENGINE_WINED3D_GL, DX_ENGINE_WINED3D_VK,
  loadSettings } from './SettingsStore';
import { normalizeRelativePath } from './AppLibraryStore';
import { GUEST_IMAGE_FILE, GUEST_IMAGE_LOCK_FILE } from './GuestImage';
import { launchOptions } from './LaunchOptions';

// The running page imports the instance record from the controller facade;
// its home is the registry that owns the ring.
export { LaunchedInstance } from './InstanceRegistry';

const SEED: string = 'winetong-ubuntu-amd64.img.gz';
const HOSTFS_PROBE: string = 'winetong-hostfs-probe.txt';
const WINE_RENDERERS: string = 'winetong-d3d-renderers.txt';
const DXVK_RELEASE: string = 'winetong-dxvk-release.txt';
const DXVK_READY: string = 'WINETONG_DXVK_READY=';
const DEFAULT_RENDERER: string = 'WINETONG_DEFAULT_RENDERER=';

// Launch/TaskQuery wire constants of the pages' session interface, mirroring
// winetong/guest/ctl/wine_ctl.h. ABI v2 carries the guest pid of the launched
// target in an OK Launch reply's 8-byte payload.
const CTL_MAGIC: number = 0x31544357;
const CTL_VERSION: number = 3;
const CTL_HEADER_SIZE: number = 24;
const CTL_LAUNCH_FIXED_SIZE: number = 16;
const CTL_MAX_PAYLOAD: number = 4096;
const CTL_OPCODE_LAUNCH: number = 3;
const CTL_OPCODE_TASK_QUERY: number = 4;
const CTL_OPCODE_PROCESS_LIST: number = 5;
const CTL_OPCODE_PROCESS_END: number = 6;
const CTL_PROCESS_RECORD_SIZE: number = 16;
const CTL_DRIVE_C: number = 0;
const CTL_DRIVE_Z: number = 1;
// Reply statuses, mirroring winetong/guest/ctl/wine_ctl.h.
const CTL_STATUS_OK: number = 0;
const CTL_STATUS_UNSUPPORTED: number = 1;
const CTL_STATUS_EINVAL: number = 2;
const CTL_STATUS_BUSY: number = 3;
const CTL_STATUS_NOT_FOUND: number = 4;

// Idle is the state before this launch has started a session. A fresh install
// waits here for the user's explicit start (the content tabs show the start
// card); a launch with the guest image already on disk auto-starts past it.
// Ended is a clean guest exit (the Wine desktop ended or the engine was
// stopped on request), distinct from Failed so the launcher offers a restart
// instead of an error. A new session can start from Idle, Ended or Failed.
export enum SessionPhase { Idle, Starting, Desktop, Failed, Ended }

// Coarse boot progress for the launcher's startup banner. The stages follow
// the guest console markers: Preparing covers the first-boot disk seed and
// the kernel boot, Linux the seatd/Weston start, Wine the prefix init and
// DXVK setup, Desktop the explorer start.
export enum BootStage { Preparing, Linux, Wine, Desktop }

// One engine maintenance request at a time. Reset removes the guest system
// disk after the worker exits; Restart keeps it.
enum EngineAction { None, Restart, Reset }

// ShellExitReport.shutdown value for a guest poweroff (mirrors the kernel's
// UML_SHUTDOWN_POWER_OFF, runtime/session/worker_report.hpp).
const GUEST_SHUTDOWN_POWER_OFF: number = 1;
// The worker's ENOTSUP before the kernel entry. The x86 engine requires
// FEAT_LSE (HWCAP bit 8); FEAT_LSE2 only selects a locked-operand mode.
const EOPNOTSUPP: number = 95;
const HWCAP_LSE_BIT: number = 8;

export enum InputAction { Key, Motion, Wheel, Button, ReleaseAll, MotionAbs, TouchButton }

export interface WineProcess {
  pid: number;
  createdLow: number;
  createdHigh: number;
  name: string;
  protectedProcess: boolean;
}

export interface WineProcessReply {
  requestId: number;
  ok: boolean;
  nextCursor: number;
  processes: WineProcess[];
}

// TaskQuery reply states (winetong_ctl_task.state), mirroring
// winetong/guest/ctl/wine_ctl.h. The running page maps these onto its state
// labels; Unknown means the guest does not know the queried request id.
export enum TaskState { Accepted = 1, Running = 2, Exited = 3, Unknown = 4 }

// UI-facing reason for a rejected Launch reply; mirrors the reply status set
// in winetong/guest/ctl/wine_ctl.h. Unknown statuses fall to 'other'.
function launchErrorKind(status: number): string {
  if (status === CTL_STATUS_NOT_FOUND) return 'not_found';
  if (status === CTL_STATUS_BUSY) return 'busy';
  if (status === CTL_STATUS_EINVAL) return 'einval';
  if (status === CTL_STATUS_UNSUPPORTED) return 'unsupported';
  return 'other';
}

// The guest surface handle for the desktop XComponent. The component side
// (components/DesktopView.ets) owns the controller callbacks; update() reads
// the geometry from here and clears the repaint flag once a frame has been
// pushed. The view measures its full viewport for boot sizing. The surface
// dimensions below describe the fitted host presentation target in pixels.
export class GuestSurface extends XComponentController {
  id: string = '';
  width: number = 0;
  height: number = 0;
  repaint: boolean = true;

  onSurfaceCreated(id: string): void {
    this.onSurfaceChanged(id, this.getXComponentSurfaceRect());
  }

  onSurfaceChanged(id: string, rect: SurfaceRect): void {
    this.id = id;
    this.width = rect.surfaceWidth;
    this.height = rect.surfaceHeight;
    this.repaint = true;
  }

  onSurfaceDestroyed(id: string): void {
    if (this.id === id) this.id = '';
  }
}

function putLe16(bytes: Uint8Array, offset: number, value: number): void {
  bytes[offset] = value & 0xff;
  bytes[offset + 1] = (value >>> 8) & 0xff;
}

function putLe32(bytes: Uint8Array, offset: number, value: number): void {
  bytes[offset] = value & 0xff;
  bytes[offset + 1] = (value >>> 8) & 0xff;
  bytes[offset + 2] = (value >>> 16) & 0xff;
  bytes[offset + 3] = (value >>> 24) & 0xff;
}

function getLe16(bytes: Uint8Array, offset: number): number {
  return bytes[offset] | (bytes[offset + 1] << 8);
}

function getLe32(bytes: Uint8Array, offset: number): number {
  return (bytes[offset] | (bytes[offset + 1] << 8) | (bytes[offset + 2] << 16) |
    (bytes[offset + 3] << 24)) >>> 0;
}

// The device ArkTS runtime returns undefined from TextEncoder.encodeInto for
// an empty input; every caller needs a real (possibly zero-length) array.
function encodeUtf8(encoder: util.TextEncoder, value: string): Uint8Array {
  return value.length > 0 ? encoder.encodeInto(value) : new Uint8Array(0);
}

// Last component of a launch path ('/' and '\' separators). Pure.
function pathBasename(path: string): string {
  const slash = Math.max(path.lastIndexOf('/'), path.lastIndexOf('\\'));
  return path.substring(slash + 1);
}

export class SessionController {
  phase: SessionPhase = SessionPhase.Idle;
  // Machine-readable cause of the last Failed transition ('start -12',
  // 'exit errno=... entry=... shutdown=...', 'hostfs-mount', ...). The
  // settings failure card shows it and the log export carries it.
  failureDetail: string = '';
  // The worker refused this host before the kernel entry because its CPU
  // lacks FEAT_LSE; no retry can change that.
  processorUnsupported: boolean = false;
  // True while the start in flight was armed automatically (a launch with the
  // guest image already on disk). The launcher suppresses the full-screen
  // boot overlay for these starts and lets the title bar carry the progress.
  backgroundStart: boolean = false;
  // First boot seeds the 6 GiB guest disk from the packaged image and takes
  // minutes; the launcher uses this to explain the wait instead of showing a
  // bare spinner. bootStage advances with the guest console markers.
  firstBoot: boolean = false;
  bootStage: BootStage = BootStage.Preparing;
  downloadUnauthorized: boolean = false;
  // Guest-reported Wine version line (the `wine --version` output above),
  // '' until the console stream carries it. Sticky across retries: the value
  // describes the media, which does not change between attempts.
  guestWineReport: string = '';
  // Structured Launch-reply bookkeeping for the launcher pages. The serial
  // advances once per drained Launch reply so a watcher can treat each reply
  // as one edge; launchReplyId carries the reply's request_id; launchAccepted
  // mirrors WINETONG_CTL_STATUS_OK and launchErrorKind maps a non-OK status
  // for the UI; launchReplyPid carries the guest pid of the independent wine
  // child from an OK reply (0 when the instance already exited or the reply
  // was an error). The running page's states keep mapping from TaskQuery.
  launchReplySerial: number = 0;
  launchReplyId: number = 0;
  launchAccepted: boolean = false;
  launchErrorKind: string = '';
  launchReplyPid: number = 0;
  // Structured TaskQuery bookkeeping for the running page (serial pattern of
  // launchReply* above): the serial advances once per drained TaskQuery reply
  // and the id/state/exit triple carries that reply.
  taskReplySerial: number = 0;
  taskReplyId: number = 0;
  taskReplyState: number = TaskState.Unknown;
  taskReplyExitCode: number = 0;
  processReply: WineProcessReply | null = null;
  supportedWineRenderers: number = 0;
  supportsDXVK: boolean = false;
  private guestOwnsRenderer: boolean = false;
  private sessionRenderer: number = DX_ENGINE_AUTO;
  private dxvkPackaged: boolean = false;
  // Launch-protocol instances accepted in this session, in acceptance order;
  // startIfNeeded clears it with the guest it replaces. The ring itself is
  // InstanceRegistry's; this field is refreshed from it at every mutation
  // point (the pages watch this field, not the registry).
  instances: LaunchedInstance[] = [];
  private readonly capture: GuestConsoleCapture = new GuestConsoleCapture();
  private readonly registry: InstanceRegistry = new InstanceRegistry();
  private readonly grant: DownloadGrant = new DownloadGrant();
  private readonly diag: SessionDiagnostics = new SessionDiagnostics();
  // cpuFeatures() text of the last start, for the FEAT_LSE test of an exit.
  private hostFeatures: string = '';
  private readonly decoder: util.TextDecoder = util.TextDecoder.create('utf-8');
  private readonly encoder: util.TextEncoder = util.TextEncoder.create('utf-8');
  private wineReady: boolean = false;
  private probeVerified: boolean = false;
  // A startIfNeeded call owns the launch path until it returns; no second
  // start may enter while it is true.
  private starting: boolean = false;
  // The settings page's restart/reset actions own one request at a time.
  // pendingAction waits for the old worker's exit edge, where a reset gets to
  // delete the disk before the fresh start. maintenance spans the stop
  // request, the replacement start and the following boot: it is released
  // only when the new session settles (Desktop) or ends (Failed/Ended).
  maintenance: boolean = false;
  // A queued poweroff request whose asynchronous result has not arrived yet.
  // Its failure is delivered through read().stopError.
  private stopping: boolean = false;
  private pendingAction: EngineAction = EngineAction.None;
  private pendingContext: common.UIAbilityContext | null = null;
  // read().exited is a level, not an edge: the native side keeps reporting a
  // dead worker until the next start attaches a terminal. The controller
  // consumes the exit once per started session, so a replacement start that
  // suspends (download authorization) cannot re-process the previous
  // worker's exit and overwrite the starting phase.
  private sessionGeneration: number = 0;
  private exitHandledGeneration: number = -1;
  // Last control-read error, logged once per distinct error so a dead relay
  // does not flood the 32 ms tick.
  private ctlReadError: number = 0;
  // The control relay is a byte stream: a header and its payload can arrive
  // in separate reads. Frames are reassembled here before parsing.
  private ctlPending: Uint8Array = new Uint8Array(0);
  private ctlPartialLength: number = -1;
  // The host view fits to the aspect chosen for the active Wine session.
  desktopAspect: number = 4 / 3;
  // Guest desktop extent in px. The desktop view supplies the physical
  // display extent (minus the rounded-corner side inset), not its own host
  // size: the host surface only letterboxes the fixed guest desktop, so
  // going full screen does not change the Wine layout.
  private desktopWidth: number = 0;
  private desktopHeight: number = 0;
  // The guest desktop actually started this session (after the resolution
  // setting). The absolute pointer device's axis range and the touch mapping
  // both use these pixels for the session's lifetime.
  private guestWidthPx: number = 0;
  private guestHeightPx: number = 0;
  // Start once the desktop extent has an initial measurement.
  private autoStartArmed: boolean = true;

  // Keep the latest usable guest desktop extent for the next launch. A
  // rotated host window does not change the active session's Wine mode.
  noteDesktopExtent(width: number, height: number, context: common.UIAbilityContext): void {
    if (width <= 0 || height <= 0) return;
    this.desktopWidth = width;
    this.desktopHeight = height;
    if (this.autoStartArmed) {
      this.autoStartArmed = false;
      // A first launch has no guest image yet: stay idle and let the start
      // card carry the user's decision. A launch with the image already on
      // disk starts in the background, so the launcher stays usable while
      // Wine boots.
      if (this.hasGuestImage(context)) {
        this.startIfNeeded(context, true);
      }
    }
  }

  private hasGuestImage(context: common.UIAbilityContext): boolean {
    try {
      return fileIo.accessSync(context.filesDir + '/' + GUEST_IMAGE_FILE);
    } catch (_) {
      return false;
    }
  }

  // Guest desktop extent in px for the running session. The desktop view maps
  // touch coordinates and touchpad deltas through these values, and the
  // absolute pointer device advertises the same axis range.
  guestDesktopWidth(): number {
    return this.guestWidthPx > 0 ? this.guestWidthPx : this.desktopWidth;
  }

  guestDesktopHeight(): number {
    return this.guestHeightPx > 0 ? this.guestHeightPx : this.desktopHeight;
  }

  // Starts the session unless one is already starting or running; the retry
  // button goes through the same path. Not awaited by callers (the download
  // picker inside can stay open for a long time); the awaits below keep the
  // authorization failures inside the local catch.
  async startIfNeeded(context: common.UIAbilityContext, background: boolean = false): Promise<void> {
    if (this.starting || session.running()) return;
    this.starting = true;
    const manager = context.resourceManager;
    this.backgroundStart = background;
    this.bootStage = BootStage.Preparing;
    this.firstBoot = !this.hasGuestImage(context);
    this.failureDetail = '';
    this.processorUnsupported = false;
    this.diag.begin(context, background, this.firstBoot);
    this.hostFeatures = session.cpuFeatures();
    this.diag.setCpu(this.hostFeatures);
    this.capture.resetTail();
    this.setPhase(SessionPhase.Starting);
    this.wineReady = false;
    this.probeVerified = false;
    this.grant.resetProbeToken();
    this.downloadUnauthorized = false;
    // A new session means a new guest: every task id of the previous one is
    // gone, so the running page's instance registry resets with it.
    this.instances = this.registry.resetSession();
    this.processReply = null;
    try {
      this.supportedWineRenderers = 0;
      this.supportsDXVK = false;
      this.guestOwnsRenderer = false;
      const rawFiles = manager.getRawFileListSync('');
      this.dxvkPackaged = rawFiles.includes(DXVK_RELEASE);
      if (rawFiles.includes(WINE_RENDERERS)) {
        const value = Number(util.TextDecoder.create('utf-8').decodeToString(manager.getRawFileContentSync(WINE_RENDERERS)));
        this.supportedWineRenderers = value === 1 || value === 2 ? value : 0;
      }
      const hostfsProbe = rawFiles.includes(HOSTFS_PROBE);
      if (hostfsProbe) {
        // Diagnostic package: the download authorization stays mandatory
        // before start, so the empty C-only download string is never passed.
        await this.grant.prepareHostFs(context);
      } else {
        // Product package: the download drive is optional. When it is not
        // authorized the guest still boots with drive C only. A directory
        // granted later takes effect on the NEXT session start; the running
        // session keeps its drives.
        try {
          if (!this.grant.restoreDownload(context)) {
            await this.grant.authorizeDownload(context);
          }
        } catch (error) {
          this.grant.clearRoots();
          this.downloadUnauthorized = true;
          hilog.warn(0, 'WineTong', 'Download directory unauthorized, starting C-only %{public}s',
            JSON.stringify(error));
        }
      }
      const seed = manager.getRawFdSync(SEED);
      try {
        const downloadFd = this.grant.downloadFd();
        const settings = loadSettings(context);
        const preferred = settings.defaultDxEngine;
        const supported = (preferred !== DX_ENGINE_WINED3D_GL || this.supportedWineRenderers >= 1) &&
          (preferred !== DX_ENGINE_WINED3D_VK || this.supportedWineRenderers >= 2);
        this.sessionRenderer = supported ? preferred : DX_ENGINE_AUTO;
        const desktop = landscapeDesktopSize(this.desktopWidth, this.desktopHeight,
          settings.highResolutionMode);
        // Low-resolution mode renders at 96 DPI and lets the host upscale;
        // high-resolution mode keeps the Windows UI scale setting.
        const wineDpi = settings.highResolutionMode ? 96 * settings.windowsScale / 100 : 96;
        this.desktopAspect = desktop.width / desktop.height;
        this.guestWidthPx = desktop.width;
        this.guestHeightPx = desktop.height;
        hilog.info(0, 'WineTong', 'Start session desktop %{public}dx%{public}d',
          desktop.width, desktop.height);
        const launch: SessionDiagLaunch = {
          background: background,
          firstBoot: this.firstBoot,
          cpuCount: settings.cpuCount,
          guestMemoryMiB: settings.guestMemoryMiB,
          dpi: wineDpi,
          renderer: this.sessionRenderer,
          audio: settings.audioEnabled,
          highResolution: settings.highResolutionMode,
          windowsScale: settings.windowsScale,
          desktopWidth: desktop.width,
          desktopHeight: desktop.height,
          downloadUnauthorized: this.downloadUnauthorized
        };
        this.diag.setLaunch(launch);
        const result = session.start(context.cacheDir, context.filesDir,
          seed.fd, seed.offset, seed.length, downloadFd, desktop.width, desktop.height, wineDpi,
          hostfsProbe, settings.cpuCount, settings.guestMemoryMiB, settings.audioEnabled,
          this.sessionRenderer);
        this.diag.setStartResult(result);
        if (result < 0) {
          hilog.error(0, 'WineTong', 'Cannot start worker, result=%{public}d', result);
          this.failureDetail = 'start ' + result;
          this.diag.setFailure(this.failureDetail);
          this.setPhase(SessionPhase.Failed);
        } else {
          // The native terminal is attached now; the worker's exit from this
          // session is the next unhandled exit edge.
          this.sessionGeneration += 1;
        }
      } finally {
        manager.closeRawFdSync(SEED);
      }
    } catch (error) {
      hilog.error(0, 'WineTong', 'Cannot prepare Wine startup: %{public}s', JSON.stringify(error));
      this.failureDetail = 'prepare';
      this.diag.setFailure(this.failureDetail);
      this.setPhase(SessionPhase.Failed);
    } finally {
      this.starting = false;
    }
  }

  // Single ownership test for the settings maintenance controls and the
  // actions they trigger. A request may not overlap a start, a queued stop or
  // another maintenance action; the UI reads this instead of composing its
  // own condition from a phase copy.
  canMaintain(): boolean {
    return !this.maintenance && !this.starting && !this.stopping &&
      this.phase !== SessionPhase.Starting;
  }

  // True while the native worker still holds a console. A failed poweroff
  // keeps it attached; the settings failure card uses this to point at
  // closing the app as the remaining recovery.
  engineRunning(): boolean {
    return session.running();
  }

  // Settings maintenance: stop the current guest and start a new one. Restart
  // keeps the guest disk and C:; Reset deletes the guest disk, the host
  // drive_c directory and the app library, so the next start seeds a fresh
  // Wine environment with no user programs or files. App settings are kept.
  // Returns false when another flow already owns the session; true means the
  // stop/start sequence is in flight and the phase reaches Desktop or Failed.
  restartEngine(context: common.UIAbilityContext): boolean {
    return this.beginEngineAction(EngineAction.Restart, context);
  }

  resetEngine(context: common.UIAbilityContext): boolean {
    return this.beginEngineAction(EngineAction.Reset, context);
  }

  private beginEngineAction(action: EngineAction, context: common.UIAbilityContext): boolean {
    if (!this.canMaintain()) return false;
    this.maintenance = true;
    this.pendingAction = action;
    this.pendingContext = context;
    // Maintenance actions are user-initiated: always show the boot overlay,
    // and it starts from the first stage again instead of carrying the stage
    // the previous session had reached.
    this.backgroundStart = false;
    this.bootStage = BootStage.Preparing;
    this.firstBoot = !this.hasGuestImage(context);
    this.setPhase(SessionPhase.Starting);
    if (session.running()) {
      const result = session.stop();
      if (result < 0) {
        hilog.error(0, 'WineTong', 'Engine stop request failed, result=%{public}d', result);
        this.failureDetail = 'stop ' + result;
        this.diag.setFailure(this.failureDetail);
        this.pendingAction = EngineAction.None;
        this.pendingContext = null;
        this.setPhase(SessionPhase.Failed);
        return false;
      }
      this.stopping = true;
      return true;
    }
    void this.completeEngineAction(action, context);
    return true;
  }

  private async completeEngineAction(action: EngineAction, context: common.UIAbilityContext): Promise<void> {
    this.pendingAction = EngineAction.None;
    this.pendingContext = null;
    try {
      if (action === EngineAction.Reset) this.removeGuestData(context);
    } catch (error) {
      hilog.error(0, 'WineTong', 'Engine reset cleanup failed: %{public}s', JSON.stringify(error));
      this.failureDetail = 'reset';
      this.diag.setFailure(this.failureDetail);
      this.setPhase(SessionPhase.Failed);
      return;
    }
    await this.startIfNeeded(context);
  }

  // One write path for the phase. A session that settles on Desktop completes
  // a pending maintenance action; a terminal state releases it too, so the
  // controls never stay disabled after the replacement ended.
  private setPhase(next: SessionPhase): void {
    const changed = this.phase !== next;
    this.phase = next;
    if (changed) {
      this.diag.event(next, this.failureDetail);
      this.diag.saveConsole(this.capture.guestLogText());
      if (next === SessionPhase.Failed || next === SessionPhase.Ended) {
        this.diag.finish();
      }
    }
    if (next === SessionPhase.Desktop || next === SessionPhase.Failed ||
      next === SessionPhase.Ended) {
      this.maintenance = false;
    }
  }

  // App/page lifecycle edge for the diagnostics timeline. A first boot that
  // fails after the app was backgrounded looks different from one that fails
  // while it stayed in front.
  noteLifecycle(detail: string): void {
    this.diag.lifecycle(detail);
  }

  // Current and previous diagnostics records for the settings log export.
  diagnosticsText(): string {
    return this.diag.exportText();
  }

  // Deletes the guest system disk and every piece of user state tied to it:
  // the host drive_c tree, the app library (its entries point into drive_c)
  // and cached icons. App settings stay. The next start copies the packaged
  // seed again and repopulates the built-in library entries.
  private removeGuestData(context: common.UIAbilityContext): void {
    this.removeTreeIfExists(context.filesDir + '/drive_c');
    this.removeTreeIfExists(context.cacheDir + '/icons');
    for (const name of ['app-library.json', GUEST_IMAGE_FILE, GUEST_IMAGE_LOCK_FILE]) {
      const path = context.filesDir + '/' + name;
      if (!fileIo.accessSync(path)) continue;
      fileIo.unlinkSync(path);
    }
    for (const name of fileIo.listFileSync(context.cacheDir)) {
      if (!name.startsWith('uml-session-')) continue;
      this.removeTree(context.cacheDir + '/' + name);
    }
  }

  private removeTreeIfExists(path: string): void {
    if (!fileIo.accessSync(path)) return;
    this.removeTree(path);
  }

  private removeTree(path: string): void {
    if (fileIo.lstatSync(path).isDirectory()) {
      for (const name of fileIo.listFileSync(path)) {
        this.removeTree(path + '/' + name);
      }
      fileIo.rmdirSync(path);
    } else {
      fileIo.unlinkSync(path);
    }
  }

  // Guest input injection; it only reaches Wine while the desktop phase is
  // live, so launcher-side keys and clicks never leak into the guest.
  input(action: InputAction, first: number, second: number): boolean {
    return this.phase === SessionPhase.Desktop && session.input(action, first, second) === 0;
  }

  // The retained guest console tail (oldest first). Consumed by the settings
  // page's log export only — never rendered in the UI.
  guestLogText(): string {
    return this.capture.guestLogText();
  }

  // Host-side roots of the guest drives for ArkTS-side fileIo access (the
  // same mappings the guest mounts through HostFS; C is intrinsic to the app
  // sandbox, Z is the granted download alias, and the raw syscall view has no
  // mount for either — see the grant unit's resolveDownloadPath). The library
  // page validates and re-locates entries against these; an empty Z root
  // means no grant yet.
  driveCRoot(context: common.Context): string {
    return context.filesDir + '/drive_c';
  }

  driveZRoot(): string {
    return this.grant.zRoot();
  }

  // One session tick (driven by the container's 32 ms timer): drains ctl
  // replies, consumes guest output, scans the report markers and presents the
  // next frame on the surface. The Starting->Desktop flip happens on the
  // first presented frame after WINETONG_READY; focus handling stays on the
  // component side.
  update(surface: GuestSurface): void {
    if (this.phase === SessionPhase.Desktop) this.drainCtl();
    const result = session.read();
    if (result.bytes.byteLength > 0) {
      const text = this.decoder.decodeToString(new Uint8Array(result.bytes), { stream: true });
      // Guest console forwarding: Starting keeps the INFO level the boot
      // markers are read from; every later phase forwards at DEBUG so an
      // interactive guest session stays debuggable without flooding the
      // default INFO view. The bounded tail below stays phase-independent
      // and keeps capturing everything for the log export.
      if (text.includes('WINETONG_GPU_X11_') || text.includes('WINETONG_GPU_WIN_')) {
        hilog.info(0, 'WineTongGpuTest', '%{public}s', forwardSlice(text));
      } else if (this.phase === SessionPhase.Starting) {
        hilog.info(0, 'WineTongGuest', '%{public}s', forwardSlice(text));
      } else {
        hilog.debug(0, 'WineTongGuest', '%{public}s', forwardSlice(text));
      }
      const report = this.capture.combineReport(text);
      if (this.guestWineReport.length === 0) {
        const found = matchWineReport(report);
        if (found.length > 0) {
          this.guestWineReport = found;
          hilog.info(0, 'WineTong', 'Guest wine report %{public}s', this.guestWineReport);
        }
      }
      this.capture.appendGuestLog(text);
      if (this.grant.hasPendingRoundtrip() && report.includes(MARKER_HOSTFS_IO_COMPLETE)) {
        this.grant.checkHostFs((): void => {
          this.failureDetail = 'hostfs-io';
          this.diag.setFailure(this.failureDetail);
          this.setPhase(SessionPhase.Failed);
        });
      }
      if (report.includes(MARKER_HOSTFS_MOUNT_FAILED)) {
        this.failureDetail = 'hostfs-mount';
        this.diag.setFailure(this.failureDetail);
        this.setPhase(SessionPhase.Failed);
      }
      if (this.dxvkPackaged && report.includes(DXVK_READY)) this.supportsDXVK = true;
      if (report.includes(DEFAULT_RENDERER)) this.guestOwnsRenderer = true;
      if (!this.wineReady && report.includes(MARKER_READY)) {
        this.wineReady = true;
        surface.repaint = true;
      }
      if (!this.probeVerified && report.includes(MARKER_PE32PLUS_PE32_IO_OK)) {
        this.probeVerified = true;
        hilog.info(0, 'WineTongGuest', MARKER_PE32PLUS_PE32_IO_OK);
      }
      if (report.includes(MARKER_LINUX_READY) && this.bootStage === BootStage.Preparing) {
        this.bootStage = BootStage.Linux;
        this.diag.event(this.phase, 'boot:linux');
        this.diag.saveConsole(this.capture.guestLogText());
      }
      if (report.includes(MARKER_WESTON_READY) && this.bootStage !== BootStage.Wine &&
        this.bootStage !== BootStage.Desktop) {
        this.bootStage = BootStage.Wine;
        this.diag.event(this.phase, 'boot:wine');
        this.diag.saveConsole(this.capture.guestLogText());
      }
      if (report.includes(MARKER_DESKTOP_STARTING) && this.bootStage !== BootStage.Desktop) {
        this.bootStage = BootStage.Desktop;
        this.diag.event(this.phase, 'boot:desktop');
        this.diag.saveConsole(this.capture.guestLogText());
      }
      if (report.includes(MARKER_SESSION_ENDED)) {
        this.wineReady = false;
        // A session-end marker during an app-requested stop belongs to that
        // flow; keep Starting so the exit branch runs the restart.
        if (this.pendingAction === EngineAction.None) this.setPhase(SessionPhase.Ended);
        session.disconnect();
        this.grant.closeHostFsZFile();
      }
      this.capture.advanceTail(report);
    }
    // read().exited is a level: the native side keeps reporting the dead
    // worker until the next start attaches a terminal. Handle it once per
    // started session, so a replacement start suspended in the download
    // authorization does not treat the old worker's exit as a new edge.
    if (result.exited && this.exitHandledGeneration !== this.sessionGeneration) {
      this.exitHandledGeneration = this.sessionGeneration;
      this.stopping = false;
      hilog.error(0, 'WineTong', 'Worker exited, errno=%{public}d entry=%{public}d shutdown=%{public}d',
        result.error, result.entry, result.shutdown);
      this.diag.setExit(result.error, result.entry, result.shutdown);
      this.diag.saveConsole(this.capture.guestLogText());
      this.grant.closeHostFsZFile();
      if (this.pendingAction !== EngineAction.None && this.pendingContext !== null) {
        const action = this.pendingAction;
        const context = this.pendingContext;
        this.pendingAction = EngineAction.None;
        this.pendingContext = null;
        void this.completeEngineAction(action, context);
        return;
      }
      // A guest poweroff is the clean session end (the Wine desktop exited or
      // init finished); other exits keep the failure state.
      if (result.shutdown !== GUEST_SHUTDOWN_POWER_OFF) {
        this.processorUnsupported = result.error === EOPNOTSUPP && result.entry < 0 &&
          !hostHasFeature(this.hostFeatures, HWCAP_LSE_BIT);
        this.failureDetail = this.processorUnsupported ? 'cpu-lse' :
          'exit errno=' + result.error + ' entry=' + result.entry + ' shutdown=' + result.shutdown;
        this.diag.setFailure(this.failureDetail);
      }
      this.setPhase(result.shutdown === GUEST_SHUTDOWN_POWER_OFF ?
        SessionPhase.Ended : SessionPhase.Failed);
      return;
    }
    // A queued poweroff that failed while the worker kept running must release
    // the maintenance flow; otherwise the boot overlay would wait forever.
    if (result.stopError !== 0 && this.stopping) {
      this.stopping = false;
      hilog.error(0, 'WineTong', 'Guest poweroff request failed errno=%{public}d', result.stopError);
      this.failureDetail = 'stop ' + result.stopError;
      this.diag.setFailure(this.failureDetail);
      this.pendingAction = EngineAction.None;
      this.pendingContext = null;
      this.setPhase(SessionPhase.Failed);
    }
    if (result.running && surface.id !== '' && surface.width > 0 && surface.height > 0) {
      // The guest desktop takes the host window's own extent, so its image is
      // never turned against the surface: the rotation argument is 0. A
      // four-argument call is refused with EINVAL and nothing is presented.
      if (session.present(BigInt(surface.id), surface.width, surface.height, 0, surface.repaint) === 0) {
        surface.repaint = false;
        if (this.phase === SessionPhase.Starting && this.wineReady) {
          this.setPhase(SessionPhase.Desktop);
        }
      }
    }
  }

  // Every ctl write is one full frame; the relay fd is never half-closed from
  // here. The reply drain (drainCtl) carries the pages' replies.
  private controlFrame(requestId: number, opcode: number, payloadLength: number): Uint8Array {
    const frame = new Uint8Array(CTL_HEADER_SIZE + payloadLength);
    putLe32(frame, 0, CTL_MAGIC);
    putLe16(frame, 4, CTL_VERSION);
    putLe16(frame, 6, opcode);
    putLe32(frame, 8, requestId);
    putLe32(frame, 12, 0);
    putLe32(frame, 16, payloadLength);
    putLe32(frame, 20, 0);
    return frame;
  }

  private buildLaunchFrame(requestId: number, drive: number, path: string, args: string[],
    workdir: string, options: number): ArrayBuffer | null {
    const pathBytes = encodeUtf8(this.encoder, path);
    const workdirBytes = encodeUtf8(this.encoder, workdir);
    let payloadLength = CTL_LAUNCH_FIXED_SIZE + pathBytes.length + workdirBytes.length;
    if (payloadLength > CTL_MAX_PAYLOAD) {
      return null;
    }
    const encodedArgs: Uint8Array[] = [];
    for (const arg of args) {
      const bytes = encodeUtf8(this.encoder, arg);
      payloadLength += bytes.length + 1;
      if (payloadLength > CTL_MAX_PAYLOAD || arg.includes('\0')) {
        return null;
      }
      encodedArgs.push(bytes);
    }
    const frame = this.controlFrame(requestId, CTL_OPCODE_LAUNCH, payloadLength);
    putLe16(frame, 24, drive);
    putLe16(frame, 26, options);
    putLe32(frame, 28, pathBytes.length);
    putLe32(frame, 32, args.length);
    putLe32(frame, 36, workdirBytes.length);
    let cursor = CTL_HEADER_SIZE + CTL_LAUNCH_FIXED_SIZE;
    frame.set(pathBytes, cursor);
    cursor += pathBytes.length;
    for (const bytes of encodedArgs) {
      frame.set(bytes, cursor);
      cursor += bytes.length;
      frame[cursor] = 0;
      cursor += 1;
    }
    frame.set(workdirBytes, cursor);
    return frame.buffer as ArrayBuffer;
  }

  // Sends one Launch frame. displayName is the running page's list label
  // (library entries pass their display name, the files page the file name);
  // it defaults to the path's last component. Returns the request id (>= 0)
  // once the frame is handed to the ctl relay, -1 on a local rejection
  // (invalid path, relay failure). A returned id only means "sent" — the
  // guest's reply settles the launch through the launchReply* fields above,
  // and an OK reply additionally registers the instance for the running page.
  sendLaunch(pathText: string, driveZ: boolean, displayName?: string, args: string[] = [],
    workdir: string = '', windowsVersion: number = 0, renderer: number = 0, directory: boolean = false): number {
    const path = directory && pathText === '' ? '.' : normalizeRelativePath(pathText);
    if (path.length === 0 || path.includes('\0') || workdir.includes('\0')) {
      return -1;
    }
    const requestId = this.registry.nextRequestId();
    const drive = driveZ ? CTL_DRIVE_Z : CTL_DRIVE_C;
    // Existing installed guest disks can still carry the old ctl. Keep their
    // application launcher behavior until the guest media is refreshed.
    if (!directory && renderer === DX_ENGINE_AUTO && !this.guestOwnsRenderer) {
      renderer = this.sessionRenderer;
      if (renderer === DX_ENGINE_AUTO || renderer === DX_ENGINE_DXVK)
        renderer = this.supportsDXVK ? DX_ENGINE_DXVK : DX_ENGINE_AUTO;
    }
    const options = launchOptions(directory, windowsVersion, renderer);
    const frame = this.buildLaunchFrame(requestId, drive, path, args, workdir, options);
    if (frame === null) {
      return -1;
    }
    const sent = session.ctlSend(frame);
    if (sent < 0) {
      return -1;
    }
    hilog.info(0, 'WineTong', 'Ctl send id=%{public}d bytes=%{public}d', requestId, sent);
    const name = displayName !== undefined && displayName.length > 0 ?
      displayName : pathBasename(path);
    this.registry.recordPendingName(requestId, name);
    this.launchAccepted = false;
    this.launchErrorKind = '';
    this.launchReplyPid = 0;
    return requestId;
  }

  // One TaskQuery frame for a specific request id — the running page's poll
  // primitive. True when the frame reached the ctl relay; the reply settles
  // through the taskReply* fields, never through this return value.
  queryTask(requestId: number): boolean {
    return session.ctlSend(this.controlFrame(requestId, CTL_OPCODE_TASK_QUERY, 0).buffer as ArrayBuffer) >= 0;
  }

  private sendProcessRequest(opcode: number, values: number[]): number {
    const id = this.registry.nextRequestId();
    const frame = this.controlFrame(id, opcode, values.length * 4);
    for (let i = 0; i < values.length; i += 1) putLe32(frame, CTL_HEADER_SIZE + i * 4, values[i]);
    const sent = session.ctlSend(frame.buffer as ArrayBuffer);
    hilog.info(0, 'WineTong', 'Ctl process op=%{public}d req=%{public}d sent=%{public}d',
      opcode, id, sent);
    return sent >= 0 ? id : -1;
  }

  listWineProcesses(cursor: number): number {
    return this.sendProcessRequest(CTL_OPCODE_PROCESS_LIST, [cursor]);
  }

  endWineProcess(process: WineProcess): number {
    return this.sendProcessRequest(CTL_OPCODE_PROCESS_END, [process.pid, process.createdLow, process.createdHigh]);
  }

  private decodeProcesses(frame: Uint8Array, requestId: number, status: number): WineProcessReply {
    const result: WineProcessReply = { requestId: requestId, ok: false, nextCursor: 0, processes: [] };
    if (status !== CTL_STATUS_OK || frame.length < CTL_HEADER_SIZE + 4) return result;
    const names = util.TextDecoder.create('utf-8');
    result.nextCursor = getLe32(frame, CTL_HEADER_SIZE);
    let offset = CTL_HEADER_SIZE + 4;
    while (offset + CTL_PROCESS_RECORD_SIZE <= frame.length) {
      const size = getLe16(frame, offset + 14);
      const nameAt = offset + CTL_PROCESS_RECORD_SIZE;
      if (size === 0 || size > frame.length - nameAt) return result;
      result.processes.push({ pid: getLe32(frame, offset), createdLow: getLe32(frame, offset + 4),
        createdHigh: getLe32(frame, offset + 8), protectedProcess: (getLe16(frame, offset + 12) & 1) !== 0,
        name: names.decodeToString(frame.subarray(nameAt, nameAt + size)) });
      offset = nameAt + size;
    }
    result.ok = offset === frame.length;
    return result;
  }

  private handleCtlFrame(frame: Uint8Array): void {
    if (frame.length < CTL_HEADER_SIZE || getLe32(frame, 0) !== CTL_MAGIC || getLe16(frame, 4) !== CTL_VERSION) {
      return;
    }
    const opcode = getLe16(frame, 6);
    const requestId = getLe32(frame, 8);
    const status = getLe32(frame, 12);
    const payloadLength = getLe32(frame, 16);
    hilog.info(0, 'WineTong',
      'Ctl frame op=%{public}d req=%{public}d status=%{public}d payload=%{public}d len=%{public}d',
      opcode, requestId, status, payloadLength, frame.length);
    if (payloadLength !== frame.length - CTL_HEADER_SIZE) return;
    if (opcode === CTL_OPCODE_LAUNCH) {
      this.launchReplyId = requestId;
      this.launchAccepted = status === CTL_STATUS_OK;
      this.launchErrorKind = status === CTL_STATUS_OK ? '' : launchErrorKind(status);
      // ABI v2: an OK reply carries the guest pid of the independent wine
      // child as int32 (0 once the instance was reaped); error replies have
      // no payload. Wrap the sign bit the same way the exit code does.
      const rawPid = status === CTL_STATUS_OK && payloadLength >= 4 ?
        getLe32(frame, CTL_HEADER_SIZE) : 0;
      this.launchReplyPid = rawPid > 0x7fffffff ? rawPid - 0x100000000 : rawPid;
      this.launchReplySerial += 1;
      const name = this.registry.consumePendingName(requestId);
      if (status === CTL_STATUS_OK && name !== undefined) {
        // Accepted: register the instance for the running page. The dedup
        // keeps the duplicate-request resend (the same request_id answered OK
        // again) at one entry — and, as in the pre-split guard, leaves the
        // observable field untouched: the refresh only fires when the ring
        // actually grew (a new array), never re-assigning the same reference.
        const ring = this.registry.registerAccepted(requestId, name);
        if (ring !== this.instances) this.instances = ring;
      }
    } else if (opcode === CTL_OPCODE_TASK_QUERY) {
      const state = payloadLength >= 8 ? frame[CTL_HEADER_SIZE] : TaskState.Unknown;
      const rawExit = payloadLength >= 8 ? getLe32(frame, CTL_HEADER_SIZE + 4) : 0;
      this.taskReplyId = requestId;
      this.taskReplyState = state;
      // exit_code travels as int32; getLe32 reads unsigned, so wrap the
      // values with the sign bit set back into the guest's signed range.
      this.taskReplyExitCode = rawExit > 0x7fffffff ? rawExit - 0x100000000 : rawExit;
      this.taskReplySerial += 1;
    } else if (opcode === CTL_OPCODE_PROCESS_LIST) {
      this.processReply = this.decodeProcesses(frame, requestId, status);
    } else if (opcode === CTL_OPCODE_PROCESS_END) {
      this.processReply = { requestId: requestId, ok: status === CTL_STATUS_OK, nextCursor: 0, processes: [] };
    }
  }

  private drainCtl(): void {
    for (let i = 0; i < 8; i++) {
      const reply = session.ctlRead();
      if (reply.pending) {
        this.parseCtlFrames();
        return;
      }
      if (reply.error !== 0) {
        if (reply.error !== this.ctlReadError) {
          hilog.warn(0, 'WineTong', 'Ctl read error=%{public}d', reply.error);
          this.ctlReadError = reply.error;
        }
        this.parseCtlFrames();
        return;
      }
      this.ctlReadError = 0;
      if (!reply.bytes) {
        this.parseCtlFrames();
        return;
      }
      hilog.info(0, 'WineTong', 'Ctl read bytes=%{public}d', reply.bytes.byteLength);
      this.appendCtl(new Uint8Array(reply.bytes));
      this.parseCtlFrames();
    }
  }

  private appendCtl(bytes: Uint8Array): void {
    const merged = new Uint8Array(this.ctlPending.length + bytes.length);
    merged.set(this.ctlPending);
    merged.set(bytes, this.ctlPending.length);
    this.ctlPending = merged;
  }

  private parseCtlFrames(): void {
    while (this.ctlPending.length >= CTL_HEADER_SIZE) {
      if (getLe32(this.ctlPending, 0) !== CTL_MAGIC || getLe16(this.ctlPending, 4) !== CTL_VERSION) {
        hilog.warn(0, 'WineTong', 'Ctl stream resync after bad header');
        this.ctlPending = new Uint8Array(0);
        return;
      }
      const payloadLength = getLe32(this.ctlPending, 16);
      if (payloadLength > CTL_MAX_PAYLOAD) {
        hilog.warn(0, 'WineTong', 'Ctl stream payload=%{public}d too large', payloadLength);
        this.ctlPending = new Uint8Array(0);
        return;
      }
      const total = CTL_HEADER_SIZE + payloadLength;
      if (this.ctlPending.length < total) {
        if (this.ctlPartialLength !== this.ctlPending.length) {
          this.ctlPartialLength = this.ctlPending.length;
          hilog.info(0, 'WineTong',
            'Ctl partial op=%{public}d req=%{public}d status=%{public}d payload=%{public}d have=%{public}d',
            getLe16(this.ctlPending, 6), getLe32(this.ctlPending, 8),
            getLe32(this.ctlPending, 12), payloadLength, this.ctlPending.length);
        }
        return;
      }
      this.ctlPartialLength = -1;
      const frame = new Uint8Array(total);
      frame.set(this.ctlPending.subarray(0, total));
      this.ctlPending = this.ctlPending.slice(total);
      this.handleCtlFrame(frame);
    }
  }
}
