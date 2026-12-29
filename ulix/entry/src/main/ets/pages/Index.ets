// Ulix desktop shell: one Debian Xfce session, started when the page appears.
// The page owns the session state and the terminal channel; settings, the
// touch gesture machines and the overlays live in service/ and components/.
import { common } from '@kit.AbilityKit';
import { util } from '@kit.ArkTS';
import { display, FrameCallback } from '@kit.ArkUI';
import { deviceInfo } from '@kit.BasicServicesKit';
import { pointer } from '@kit.InputKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import terminal from 'libulix_terminal.so';
import { BootSplash } from '../components/BootSplash';
import { ConsoleLog } from '../components/ConsoleLog';
import { DesktopKeyboard } from '../components/DesktopKeyboard';
import { FailureCard } from '../components/FailureCard';
import { PortForwardPanel } from '../components/PortForwardPanel';
import { SettingsPanel } from '../components/SettingsPanel';
import { DesktopIme } from '../service/DesktopIme';
import { DesktopResize, displayExtent, unpackDisplayExtent } from '../service/DesktopResize';
import { ToolsLayer } from '../components/ToolsLayer';
import {
  cornerSafeExtent,
  ScreenCorner,
} from '../service/DesktopGeometry';
import {
  DesktopSettings,
  effectiveDpi,
  GIB,
  loadSettings,
  saveForwards,
  saveSettings,
} from '../service/DesktopSettings';
import { SessionLauncher } from '../service/SessionLauncher';
import { FORWARD_MAX_RULES, parseForwardRule, parseForwardRules } from '../service/PortForwarding';
import { GuestGestures, InputAction, InputSender } from '../service/GuestGestures';
import { hostToGuestPointerScale } from '../service/TouchpadPlan';

const MAX_HOST_FORWARD_LENGTH: number = 127;
const MAX_LOG_CHARS: number = 131072;
const GUEST_DISK_SEED: string = 'ulix-debian.img.gz';
const DPI_SYSTEM_FALLBACK: number = 320;
// Keep the narrowed desktop clear of the corner antialiasing.
const CORNER_MARGIN_PX: number = 2;
// The boot splash stays up until the guest reports the desktop on screen.
// A session that never reports it (no panel or desktop window) is revealed
// after this long, so a desktop with an unusual layout is still usable.
const READY_FALLBACK_MS: number = 120000;

enum SessionPhase { Idle, Starting, Running, Failed }
enum DesktopProgress { None, Starting, Ready, StartFailed, Ended }
enum MaintenanceAction { None, Restart, Reset }

class DesktopFocusCallback extends FrameCallback {
  private readonly focus: () => void;

  constructor(focus: () => void) {
    super();
    this.focus = focus;
  }

  onIdle(_timeLeftInNano: number): void {
    this.focus();
  }
}

class DesktopSurface extends XComponentController {
  id: string = '';
  width: number = 0;
  height: number = 0;
  repaint: boolean = false;
  onGeometry: (width: number, height: number) => void = () => {};

  onSurfaceCreated(id: string): void {
    this.onSurfaceChanged(id, this.getXComponentSurfaceRect());
  }

  onSurfaceChanged(id: string, rect: SurfaceRect): void {
    this.id = id;
    this.width = rect.surfaceWidth;
    this.height = rect.surfaceHeight;
    this.repaint = true;
    this.onGeometry(this.width, this.height);
  }

  onSurfaceDestroyed(id: string): void {
    if (this.id === id) this.id = '';
  }
}

@Entry
@Component
struct Index {
  @State private phase: SessionPhase = SessionPhase.Idle;
  @State private desktopProgress: DesktopProgress = DesktopProgress.None;
  @State private desktopFrame: boolean = false;
  // The guest reported the desktop on screen: the boot splash is gone and
  // the surface takes input. Frames may arrive long before this.
  @State private desktopVisible: boolean = false;
  @State private keyboardOpen: boolean = false;
  @State private showForwards: boolean = false;
  @State private showLog: boolean = false;
  @State private showSettings: boolean = false;
  @State private logText: string = '';
  @State private forwardsText: string = '';
  @State private settings: DesktopSettings = new DesktopSettings();
  @State private surfaceWidth: number = 0;
  @State private surfaceHeight: number = 0;
  // The desktop surface shrinks to the corner-safe rectangle when the page
  // covers the whole display; these are its vp size and horizontal shift.
  @State private desktopInset: boolean = false;
  @State private desktopWidthVp: number = 0;
  @State private desktopHeightVp: number = 0;
  @State private desktopOffsetVp: number = 0;
  private readonly ime: DesktopIme = new DesktopIme(
    terminal.desktopImeStart, terminal.desktopImeStop, terminal.desktopImeSend,
  );
  private readonly desktopResize: DesktopResize = new DesktopResize();
  private viewportWidthVp: number = 0;
  private viewportHeightVp: number = 0;
  private readonly surface: DesktopSurface = new DesktopSurface();
  private readonly gestures: GuestGestures = new GuestGestures();
  private poll: number = -1;
  private pageVisible: boolean = true;
  private started: boolean = false;
  private maintenance: MaintenanceAction = MaintenanceAction.None;
  // The guest's desktop service is running (it printed ULIX_GUEST_READY);
  // the transition is logged once.
  private guestReady: boolean = false;
  private resizeReady: boolean = false;
  private desktopRevision: number = 0;
  private guestWidthPx: number = 0;
  private guestHeightPx: number = 0;
  // Host page size in px. Unlike surfaceWidth, this does not change when the
  // desktop surface shrinks for the corner inset.
  private hostWidthPx: number = 0;
  private hostHeightPx: number = 0;
  private desktopGeometryApplied: boolean = false;
  // One launch flow waits for the saved settings, the first surface extent
  // and the Download grant, then starts the worker once.
  private readonly launcher: SessionLauncher = new SessionLauncher();
  // Physical mouse anchor (host vp).
  private pointerX: number = 0;
  private pointerY: number = 0;
  private pointerSet: boolean = false;
  // The guest renders its own X cursor. Hide the HarmonyOS pointer while it
  // is over the desktop surface so the two cursors do not overlap.
  private pointerOverDesktop: boolean = false;
  private systemPointerHidden: boolean = false;
  private systemPointerInitialized: boolean = false;
  private presentError: number = 0;
  private nextFrame: number = 0;
  private firstFrameAt: number = 0;
  private closing: boolean = false;
  // Every guest input goes through the sender, which refuses input until the
  // desktop is visible; the gesture machines hold this reference for the
  // click pulse timer.
  private readonly sender: InputSender = (action: InputAction, first: number, second: number): boolean => {
    return this.sendInput(action, first, second);
  };

  aboutToAppear(): void {
    this.loadPreferences();
    this.surface.onGeometry = (width: number, height: number) => {
      this.surfaceWidth = width;
      this.surfaceHeight = height;
      // The first surface is the full page; later changes are the desktop
      // surface shrinking to the corner-safe rectangle and must not move the
      // host extent.
      if (this.hostWidthPx <= 0 || this.hostHeightPx <= 0) {
        this.hostWidthPx = width;
        this.hostHeightPx = height;
      }
      this.launcher.surfaceExtentReady();
      this.ensureLaunch();
    };
    this.ensureLaunch();
    this.poll = setInterval(() => {
      this.readSession();
      this.drawDesktop();
      this.updateIme();
      if (this.pageVisible && this.desktopVisible && this.resizeReady) {
        if (this.ime.occupiesViewport()) {
          this.desktopResize.defer();
        } else {
          this.desktopResize.flush((width: number, height: number): number =>
            terminal.resizeDisplay(width, height, false));
        }
      }
      this.updateSystemPointer();
    }, 24);
  }

  aboutToDisappear(): void {
    this.ime.close(this.getUIContext());
    this.pageVisible = false;
    this.updateSystemPointer();
    clearInterval(this.poll);
    this.launcher.dispose();
    this.releaseInput();
    this.detachDesktop();
    if (this.started) terminal.stop();
  }

  onPageHide(): void {
    this.ime.close(this.getUIContext());
    this.pageVisible = false;
    this.updateSystemPointer();
    this.releaseInput();
    this.detachDesktop();
  }

  onPageShow(): void {
    this.pageVisible = true;
    this.surface.repaint = true;
    this.requestDesktopFocus();
    this.updateSystemPointer();
  }

  private systemDpi(): number {
    try {
      const dpi = display.getDefaultDisplaySync().densityDPI;
      if (Number.isFinite(dpi) && dpi > 0) return Math.round(dpi);
    } catch (err) {
      hilog.warn(0, 'Ulix', 'Cannot read display density: %{public}s', JSON.stringify(err));
    }
    return DPI_SYSTEM_FALLBACK;
  }

  // Sandbox's desktop baseline: the system density halved on tablets/phones,
  // a fixed 168 on 2in1. The user scale multiplies that baseline.
  private baselineDpi(): number {
    if (deviceInfo.deviceType === deviceInfo.DeviceTypes.TYPE_2IN1) return 168;
    return Math.max(48, Math.round(this.systemDpi() / 2));
  }

  private effectiveDpi(): number {
    return effectiveDpi(this.baselineDpi(), this.settings.dpiScale);
  }

  // The guest desktop resolution is the full page, narrowed horizontally when
  // the page covers the whole display so the rounded screen corners stay
  // outside the visible desktop. The forced fullscreen setting skips the
  // inset and renders edge to edge.
  private applyDesktopGeometry(): void {
    let hostWidth = this.hostWidthPx;
    let hostHeight = this.hostHeightPx;
    if (hostWidth <= 0 || hostHeight <= 0) {
      hostWidth = this.surfaceWidth;
      hostHeight = this.surfaceHeight;
    }
    if (hostWidth <= 0 || hostHeight <= 0) return;
    const ui = this.getUIContext();
    let guestWidth = hostWidth;
    let guestHeight = hostHeight;
    let offsetVp = 0;
    let inset = false;
    let cornerLeft = 0;
    let cornerRight = 0;
    if (!this.settings.forceFullscreen) {
      try {
        const screen = display.getDefaultDisplaySync();
        // The inset only applies while the page covers the display; a
        // freeform or split window keeps its own extent.
        if (Math.abs(hostWidth - screen.width) <= 2 && Math.abs(hostHeight - screen.height) <= 2) {
          const corners: ScreenCorner[] = [];
          for (const corner of screen.getRoundedCorner()) {
            corners.push({ type: corner.type, x: corner.position.x, radius: corner.radius });
          }
          const extent = cornerSafeExtent(screen.width, screen.height, corners, CORNER_MARGIN_PX);
          // Reject implausible corner data instead of rendering a sliver.
          if (extent.width < screen.width && extent.width > screen.width / 2) {
            guestWidth = extent.width;
            guestHeight = extent.height;
            cornerLeft = extent.leftInset;
            cornerRight = extent.rightInset;
            offsetVp = (ui.px2vp(extent.leftInset) - ui.px2vp(extent.rightInset)) / 2;
            inset = true;
          }
        }
      } catch (err) {
        hilog.warn(0x0000, 'Ulix', 'Cannot read rounded corners: %{public}s', JSON.stringify(err));
      }
    }
    const target = displayExtent(guestWidth, guestHeight);
    if (!this.started) {
      this.guestWidthPx = target.width;
      this.guestHeightPx = target.height;
    }
    this.desktopResize.note(target.width, target.height);
    this.desktopInset = inset;
    this.viewportWidthVp = ui.px2vp(guestWidth);
    this.viewportHeightVp = ui.px2vp(guestHeight);
    this.fitDesktopSurface();
    this.desktopOffsetVp = offsetVp;
    this.desktopGeometryApplied = true;
    hilog.info(0x0000, 'Ulix',
      'desktop extent host=%{public}dx%{public}d guest=%{public}dx%{public}d inset=%{public}d corners=%{public}d/%{public}d forced=%{public}d',
      hostWidth, hostHeight, guestWidth, guestHeight, inset ? 1 : 0, cornerLeft, cornerRight,
      this.settings.forceFullscreen ? 1 : 0);
  }

  private fitDesktopSurface(): void {
    const aspect = this.guestWidthPx / this.guestHeightPx;
    this.desktopWidthVp = Math.min(this.viewportWidthVp, this.viewportHeightVp * aspect);
    this.desktopHeightVp = Math.min(this.viewportHeightVp, this.viewportWidthVp / aspect);
  }

  // Hands the current page state to the single launch flow. Repeated calls
  // are the flow's ordinary input: prerequisites may arrive in any order.
  private ensureLaunch(): void {
    const context = this.hostContext();
    if (context === undefined) return;
    this.launcher.start(context, (downloadFd: number): boolean => this.launchSession(downloadFd));
  }

  // The launch flow's terminal step: everything it waited for is ready, so
  // this is the only place that starts the worker.
  private launchSession(downloadFd: number): boolean {
    const context = this.hostContext();
    if (context === undefined) return false;
    if (this.started || this.phase === SessionPhase.Starting || this.phase === SessionPhase.Running) {
      return true;
    }
    if (!this.desktopGeometryApplied) this.applyDesktopGeometry();
    if (this.guestWidthPx <= 0 || this.guestHeightPx <= 0) return false;
    const manager = context.resourceManager;
    const dpi = this.effectiveDpi();
    // The guest runs at the desktop extent; the DPI reaches the guest on the
    // kernel command line and scales fonts, GTK controls, panels and icons.
    const guestWidth = this.guestWidthPx;
    const guestHeight = this.guestHeightPx;
    this.pointerSet = false;
    this.gestures.reset(this.sender);
    this.gestures.resetCursor();
    try {
      const seed = manager.getRawFdSync(GUEST_DISK_SEED);
      try {
        const pid = terminal.start(context.cacheDir, context.filesDir, seed.fd, seed.offset, seed.length,
          guestWidth, guestHeight, this.settings.cpuCount, this.settings.memoryGiB * GIB, this.forwardSpecs(),
          downloadFd, dpi);
        if (pid < 0) {
          this.phase = SessionPhase.Failed;
          hilog.error(0x0000, 'Ulix', 'cannot start worker: %{public}d', pid);
          this.toast($r('app.string.worker_error'));
          return false;
        }
        this.started = true;
        this.desktopResize.begin(guestWidth, guestHeight);
        this.phase = SessionPhase.Starting;
        this.guestReady = false;
        this.resizeReady = false;
        this.desktopProgress = DesktopProgress.None;
        this.desktopRevision = 0;
        this.desktopFrame = false;
        this.desktopVisible = false;
        this.firstFrameAt = 0;
        this.presentError = 0;
        this.logText = '';
        hilog.info(0x0000, 'Ulix',
          'worker started pid=%{public}d host=%{public}dx%{public}d guest=%{public}dx%{public}d dpi=%{public}d scale=%{public}s cpus=%{public}d memory=%{public}d',
          pid, this.hostWidthPx, this.hostHeightPx, guestWidth, guestHeight, dpi,
          this.settings.dpiScale.toFixed(2), this.settings.cpuCount, this.settings.memoryGiB);
        return true;
      } finally {
        manager.closeRawFdSync(GUEST_DISK_SEED);
      }
    } catch (err) {
      this.phase = SessionPhase.Failed;
      hilog.error(0x0000, 'Ulix', 'cannot open boot media: %{public}s', JSON.stringify(err));
      this.toast($r('app.string.media_error'));
      return false;
    }
  }

  private toast(message: ResourceStr): void {
    this.getUIContext().getPromptAction().showToast({ message: message });
  }

  private readSession(): void {
    if (!this.started) return;
    const result = terminal.read();
    if (result.stopError !== 0 && this.maintenance !== MaintenanceAction.None) {
      this.maintenance = MaintenanceAction.None;
      this.toast($r('app.string.worker_error'));
    }
    if (result.guestReady && result.running && !this.guestReady) {
      hilog.info(0x0000, 'Ulix', 'guest desktop service started');
    }
    this.guestReady = result.guestReady && result.running;
    this.appendLog(result.bytes);
    this.resizeReady = this.resizeReady || this.logText.includes('ULIX_DESKTOP_RESIZE_READY');
    if (result.desktopRevision !== this.desktopRevision) {
      this.desktopRevision = result.desktopRevision;
      if (result.desktop === DesktopProgress.Ended) {
        if (this.maintenance === MaintenanceAction.None) {
          this.leaveDesktop();
          return;
        }
      } else {
        this.desktopProgress = result.desktop;
      }
      if (result.desktop === DesktopProgress.StartFailed) {
        this.desktopFrame = false;
        this.desktopVisible = false;
        this.releaseInput();
      }
      if (result.desktop === DesktopProgress.Ready) this.showDesktop();
    }
    if (!this.failed() && !this.desktopVisible && this.firstFrameAt > 0 &&
      Date.now() - this.firstFrameAt > READY_FALLBACK_MS) {
      hilog.warn(0x0000, 'Ulix', 'desktop ready marker missing; showing the desktop');
      this.showDesktop();
    }
    if (result.running && this.phase !== SessionPhase.Running &&
      (this.phase === SessionPhase.Starting || result.bytes.byteLength > 0)) {
      this.phase = SessionPhase.Running;
    }
    if (result.exited) {
      this.ime.close(this.getUIContext());
      const action = this.maintenance;
      this.maintenance = MaintenanceAction.None;
      this.started = false;
      this.launcher.sessionEnded();
      this.desktopFrame = false;
      this.desktopVisible = false;
      this.guestReady = false;
      hilog.info(0x0000, 'Ulix', 'worker ended errno=%{public}d entry=%{public}d shutdown=%{public}d',
        result.error, result.entry, result.shutdown);
      if (result.error !== 0 || result.entry !== 0 || result.shutdown !== 1) {
        hilog.error(0x0000, 'Ulix', 'worker ended errno=%{public}d entry=%{public}d shutdown=%{public}d',
          result.error, result.entry, result.shutdown);
      }
      if (action !== MaintenanceAction.None) {
        this.finishMaintenance(action);
        return;
      }
      if (result.shutdown === 1) {
        this.leaveDesktop();
        return;
      }
      this.phase = SessionPhase.Failed;
    }
  }

  private appendLog(bytes: ArrayBuffer): void {
    if (bytes.byteLength === 0) return;
    try {
      const decoder = util.TextDecoder.create('utf-8', { ignoreBOM: true });
      const text = decoder.decodeToString(new Uint8Array(bytes));
      if (text.length === 0) return;
      this.logText += text;
      if (this.logText.length > MAX_LOG_CHARS) {
        this.logText = this.logText.slice(this.logText.length - MAX_LOG_CHARS);
      }
      this.mirrorConsole(text);
    } catch (err) {
      hilog.warn(0x0000, 'Ulix', 'cannot decode console output: %{public}s', JSON.stringify(err));
    }
  }

  // Diagnostic: mirror every guest console chunk into hilog under a
  // dedicated tag, so the whole transcript survives the console ring.
  private mirrorConsole(text: string): void {
    const chunk = 300;
    for (let i = 0; i < text.length; i += chunk) {
      hilog.info(0x0000, 'UMLConsole', '%{public}s', text.slice(i, i + chunk));
    }
  }

  private forwardSpecs(): string[] {
    const specs: string[] = [];
    for (const line of this.forwardsText.split('\n')) {
      const spec = line.trim();
      if (spec.length === 0 || spec.length > MAX_HOST_FORWARD_LENGTH || specs.length >= FORWARD_MAX_RULES) {
        continue;
      }
      // An invalid spec would make the worker reject the session; skip it.
      if (!parseForwardRule(spec).valid) continue;
      specs.push(spec);
    }
    return specs;
  }

  private forwardRuleCount(): number {
    let count = 0;
    for (const rule of parseForwardRules(this.forwardsText)) {
      if (rule.valid) count++;
    }
    return count;
  }

  private hostContext(): common.UIAbilityContext | undefined {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  private persistSettings(): void {
    const context = this.hostContext();
    if (context !== undefined) saveSettings(context, this.settings);
  }

  private async loadPreferences(): Promise<void> {
    const context = this.hostContext();
    if (context !== undefined) {
      this.forwardsText = await loadSettings(context, this.settings);
      for (const rule of parseForwardRules(this.forwardsText)) {
        if (!rule.valid) hilog.warn(0x0000, 'Ulix', 'skipping invalid forward rule: %{public}s', rule.spec);
      }
    }
    this.launcher.preferencesLoaded();
    // The surface may have been created before this async load finished.
    this.ensureLaunch();
  }

  private openSettings(): void {
    this.ime.close(this.getUIContext());
    this.releaseInput();
    this.showSettings = true;
  }

  private closeSettings(): void {
    this.showSettings = false;
    this.persistSettings();
    this.requestDesktopFocus();
  }

  // Every failure (worker start, worker exit, X server start) is recovered by
  // restarting the whole session: the desktop is a guest service.
  private retry(): void {
    this.restartDesktop();
  }

  private leaveDesktop(): void {
    if (this.closing) return;
    this.closing = true;
    this.releaseInput();
    const context = this.hostContext();
    if (context === undefined) return;
    context.terminateSelf().catch(() => {});
  }

  private restartDesktop(): void {
    this.maintainSession(MaintenanceAction.Restart);
  }

  private maintainSession(action: MaintenanceAction): void {
    const pending = this.maintenance;
    if (pending !== MaintenanceAction.None && pending !== action) return;
    this.showSettings = false;
    this.releaseInput();
    // Re-read the display corners and the forced-fullscreen setting.
    this.desktopGeometryApplied = false;
    if (!this.started) {
      this.finishMaintenance(action);
      return;
    }
    this.maintenance = action;
    const result = terminal.stop();
    if (result !== 0 && pending === MaintenanceAction.None) {
      this.maintenance = MaintenanceAction.None;
      hilog.warn(0, 'Ulix', 'cannot stop worker: %{public}d', result);
      this.toast($r('app.string.worker_error'));
    }
  }

  private finishMaintenance(action: MaintenanceAction): void {
    this.phase = SessionPhase.Idle;
    this.desktopProgress = DesktopProgress.None;
    this.desktopRevision = 0;
    if (action === MaintenanceAction.Reset) {
      const context = this.hostContext();
      const result = context === undefined ? -1 : terminal.resetDisk(context.filesDir);
      if (result !== 0) {
        hilog.error(0, 'Ulix', 'cannot reset guest disk: %{public}d', result);
        this.phase = SessionPhase.Failed;
        this.toast($r('app.string.reset_disk_error'));
        return;
      }
      hilog.info(0, 'Ulix', 'Linux disk reset complete');
    }
    this.ensureLaunch();
  }

  private emit(action: InputAction, first: number, second: number): boolean {
    this.gestures.flushPulse(this.sender);
    return this.sendInput(action, first, second);
  }

  private sendInput(action: InputAction, first: number, second: number): boolean {
    if (this.phase !== SessionPhase.Running || !this.desktopVisible) return false;
    return terminal.input(action, first, second) === 0;
  }

  private releaseInput(): void {
    this.gestures.reset(this.sender);
    this.pointerSet = false;
    if (this.phase === SessionPhase.Running && this.started) {
      terminal.input(InputAction.ReleaseAll, 0, 0);
    }
  }

  private detachDesktop(): void {
    if (this.started && this.surface.id !== '') {
      terminal.present(BigInt(0), 0, 0, 0, false);
    }
  }

  private drawDesktop(): void {
    if (!this.pageVisible || this.surface.id === '' || this.phase !== SessionPhase.Running) {
      this.detachDesktop();
      return;
    }
    if (this.desktopProgress === DesktopProgress.None && !this.desktopFrame) return;
    if (this.surface.width <= 0 || this.surface.height <= 0 || Date.now() < this.nextFrame) return;
    this.nextFrame = Date.now() + 32;
    // The guest desktop takes the host window's own extent, so its image is
    // never turned against the surface: the rotation argument is 0.
    const result = terminal.present(BigInt(this.surface.id), this.surface.width, this.surface.height, 0,
      this.surface.repaint);
    if (result === 0) {
      this.surface.repaint = false;
      this.presentError = 0;
      const extent = unpackDisplayExtent(terminal.displayExtent());
      if (extent.width > 0 && extent.height > 0 &&
        (extent.width !== this.guestWidthPx || extent.height !== this.guestHeightPx)) {
        this.releaseInput();
        this.gestures.resetCursor();
        this.guestWidthPx = extent.width;
        this.guestHeightPx = extent.height;
        this.fitDesktopSurface();
      }
      if (!this.desktopFrame) {
        this.desktopFrame = true;
        this.firstFrameAt = Date.now();
        this.requestDesktopFocus();
      }
    } else if (result !== -11 && result !== this.presentError) {
      this.surface.repaint = true;
      this.presentError = result;
      hilog.error(0, 'Ulix', 'desktop present error=%{public}d', result);
    }
  }

  // The guest has drawn its desktop (or the fallback expired): drop the boot
  // splash and hand the surface its input.
  private showDesktop(): void {
    if (this.desktopVisible) return;
    this.desktopVisible = true;
    this.requestDesktopFocus();
  }

  private requestDesktopFocus(): void {
    const context = this.getUIContext();
    context.postFrameCallback(new DesktopFocusCallback(() => {
      if (!this.desktopFrame) return;
      try {
        context.getFocusController().requestFocus('ulix-desktop');
      } catch (err) {
        hilog.warn(0, 'Ulix', 'Cannot focus desktop: %{public}s', JSON.stringify(err));
      }
    }));
  }

  private noteHostExtent(widthPx: number, heightPx: number): void {
    if (!(widthPx > 0 && heightPx > 0)) return;
    if (Math.abs(widthPx - this.hostWidthPx) <= 2 && Math.abs(heightPx - this.hostHeightPx) <= 2) return;
    this.hostWidthPx = widthPx;
    this.hostHeightPx = heightPx;
    if (this.desktopGeometryApplied && this.maintenance === MaintenanceAction.None)
      this.applyDesktopGeometry();
  }

  // Physical mouse: relative motion, buttons and the wheel. The first event
  // only anchors the pointer.
  private move(x: number, y: number): void {
    if (!this.pointerSet) {
      this.pointerSet = true;
      this.pointerX = x;
      this.pointerY = y;
      return;
    }
    const scale = hostToGuestPointerScale(this.guestWidthPx, this.surfaceWidthVp());
    const dx = Math.round((x - this.pointerX) * scale);
    const dy = Math.round((y - this.pointerY) * scale);
    if ((dx !== 0 || dy !== 0) && this.emit(InputAction.Motion, dx, dy)) {
      this.pointerX = x;
      this.pointerY = y;
    }
  }

  private surfaceWidthVp(): number {
    return this.getUIContext().px2vp(this.surfaceWidth);
  }

  private surfaceHeightVp(): number {
    return this.getUIContext().px2vp(this.surfaceHeight);
  }

  private systemPointerShouldHide(): boolean {
    return this.pageVisible && this.desktopVisible && this.pointerOverDesktop &&
      !this.keyboardOpen && !this.showLog && !this.showForwards && !this.showSettings &&
      !this.failed();
  }

  // The guest renders the X cursor in its framebuffer. The HarmonyOS pointer
  // must be hidden while it is over that surface, and restored over host
  // overlays, outside the desktop, or when the page is not visible.
  private updateSystemPointer(): void {
    const hide = this.systemPointerShouldHide();
    if (this.systemPointerInitialized && hide === this.systemPointerHidden) return;
    try {
      pointer.setPointerVisibleSync(!hide);
      this.systemPointerHidden = hide;
      this.systemPointerInitialized = true;
      hilog.info(0, 'Ulix', 'system-pointer %{public}s over-desktop=%{public}d desktop=%{public}d',
        hide ? 'HIDE' : 'SHOW', this.pointerOverDesktop ? 1 : 0, this.desktopVisible ? 1 : 0);
    } catch (err) {
      hilog.warn(0, 'Ulix', 'system-pointer failed: %{public}s', JSON.stringify(err));
    }
  }

  // Touch goes to the touchpad when it is active, otherwise straight to the
  // guest at the finger position. The frame carries the current geometry.
  private touch(event: TouchEvent): void {
    if (event.type === TouchType.Cancel) {
      this.releaseInput();
      return;
    }
    this.gestures.setFrame(this.surfaceWidthVp(), this.surfaceHeightVp(), this.guestWidthPx, this.guestHeightPx,
      this.settings.touchpadSpeed);
    if (this.touchpadActive()) {
      this.gestures.pad(event, this.sender);
    } else {
      this.gestures.direct(event, this.sender);
    }
  }

  // The keyboard layer sits above the desktop and consumes only its own
  // touches, so the touchpad keeps working everywhere else while it is open.
  private touchpadActive(): boolean {
    return this.settings.touchpadEnabled;
  }

  private updateIme(): void {
    const active = this.pageVisible && this.desktopVisible && !this.closing &&
      !this.showSettings && !this.showForwards && !this.showLog;
    this.ime.update(this.getUIContext(), active, this.settings.autoShowIme, this.keyboardOpen);
  }

  private toggleKeyboard(): void {
    if (!this.keyboardOpen) this.releaseInput();
    this.keyboardOpen = !this.keyboardOpen;
    if (!this.keyboardOpen) {
      this.releaseInput();
      this.gestures.resetCursor();
      this.requestDesktopFocus();
    }
  }

  private closeKeyboard(): void {
    this.releaseInput();
    this.keyboardOpen = false;
    this.gestures.resetCursor();
    this.requestDesktopFocus();
  }

  private toggleTouchpad(): void {
    this.releaseInput();
    this.gestures.resetCursor();
    if (this.touchpadActive()) {
      this.settings.touchpadEnabled = false;
    } else {
      this.settings.touchpadEnabled = true;
      if (this.keyboardOpen) {
        this.keyboardOpen = false;
        this.requestDesktopFocus();
      }
    }
    this.persistSettings();
  }

  private keyboardKey(code: number, down: boolean): void {
    this.emit(InputAction.Key, code, down ? 1 : 0);
  }

  private failed(): boolean {
    return this.phase === SessionPhase.Failed || this.desktopProgress === DesktopProgress.StartFailed ||
      this.desktopProgress === DesktopProgress.Ended;
  }

  private failureTitle(): string {
    if (this.desktopProgress === DesktopProgress.StartFailed) return '桌面启动失败';
    if (this.desktopProgress === DesktopProgress.Ended) return '桌面已退出';
    if (this.phase === SessionPhase.Failed) return 'Linux 会话已结束';
    return 'Linux 桌面未能启动';
  }

  private failureDetail(): string {
    if (this.desktopProgress === DesktopProgress.StartFailed) {
      return 'Xorg 未能启动。可查看日志，或重试启动桌面。';
    }
    if (this.desktopProgress === DesktopProgress.Ended) {
      return '桌面会话已经结束，可以重新启动。';
    }
    return 'Linux 会话未能保持运行。请重试，或查看日志定位原因。';
  }

  @Builder
  private desktopView() {
    // The desktop surface is drawn inside the corner-safe rectangle when the
    // page covers the whole display. In every other case it fills the page.
    Stack() {
      XComponent({ type: XComponentType.SURFACE, controller: this.surface })
        .width('100%')
        .height('100%')
        .id('ulix-desktop')
        .backgroundColor(Color.Black)
        .focusable(this.desktopVisible)
        .focusOnTouch(true)
        .onBlur(() => this.releaseInput())
        .onKeyEvent((event: KeyEvent) => {
          const sent = this.emit(InputAction.Key, event.keyCode, event.type === KeyType.Down ? 1 : 0);
          if (sent) event.stopPropagation();
          return sent;
        })
        .onHover((hovering: boolean) => {
          this.pointerOverDesktop = hovering;
          this.updateSystemPointer();
          if (!hovering) this.releaseInput();
        })
        .onMouse((event: MouseEvent) => {
          if (!this.desktopVisible) return;
          if (event.action === MouseAction.Move || event.action === MouseAction.Press ||
            event.action === MouseAction.Release) {
            this.move(event.x, event.y);
          }
          if (event.action === MouseAction.Press || event.action === MouseAction.Release) {
            let button = -1;
            if (event.button === MouseButton.Left) button = 0;
            if (event.button === MouseButton.Right) button = 1;
            if (event.button === MouseButton.Middle) button = 2;
            if (button >= 0) {
              this.emit(InputAction.Button, button, event.action === MouseAction.Press ? 1 : 0);
            }
          }
        })
        .onAxisEvent((event: AxisEvent) => {
          if (event.action !== AxisAction.UPDATE && event.action !== AxisAction.BEGIN) return;
          const horizontal = Math.sign(event.getHorizontalAxisValue());
          const vertical = -Math.sign(event.getVerticalAxisValue());
          if (horizontal !== 0 || vertical !== 0) this.emit(InputAction.Wheel, horizontal, vertical);
        })
        .onTouch((event: TouchEvent) => {
          if (!this.desktopVisible || event.source !== SourceType.TouchScreen) return;
          this.touch(event);
          if (event.type === TouchType.Up) this.requestDesktopFocus();
        })
    }
    .width(this.desktopWidthVp || '100%')
    .height(this.desktopHeightVp || '100%')
    .offset({ x: this.desktopOffsetVp })
  }

  @Builder
  private keyboardLayer() {
    Column() {
      DesktopKeyboard({
        onKey: (code: number, down: boolean) => this.keyboardKey(code, down),
        onClose: () => this.closeKeyboard(),
      })
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.End)
    .hitTestBehavior(HitTestMode.Transparent)
  }

  build() {
    Stack() {
      this.desktopView()
      if (!this.desktopVisible && !this.failed()) {
        BootSplash()
      }
      if (this.failed()) {
        FailureCard({
          title: this.failureTitle(),
          detail: this.failureDetail(),
          onRetry: () => this.retry(),
          onLog: () => {
            this.showLog = true;
          },
        })
      }
      if (this.desktopVisible && !this.showLog && !this.showForwards && !this.showSettings) {
        ToolsLayer({
          settings: this.settings,
          touchpadActive: this.touchpadActive(),
          keyboardOpen: this.keyboardOpen,
          desktopInset: this.desktopInset,
          desktopWidthVp: this.desktopWidthVp,
          desktopHeightVp: this.desktopHeightVp,
          desktopOffsetVp: this.desktopOffsetVp,
          surfaceWidth: this.surfaceWidth,
          surfaceHeight: this.surfaceHeight,
          onToggleTouchpad: () => this.toggleTouchpad(),
          onToggleKeyboard: () => this.toggleKeyboard(),
          onSettings: () => this.openSettings(),
          onCollapse: () => this.requestDesktopFocus(),
          onPersist: () => this.persistSettings(),
        })
      }
      if (this.keyboardOpen && this.desktopVisible && !this.showSettings) this.keyboardLayer()
      if (this.showLog) {
        ConsoleLog({ text: this.logText, onClose: () => {
          this.showLog = false;
        } })
      }
      if (this.showForwards) {
        PortForwardPanel({
          forwardsText: $forwardsText,
          onPersist: () => {
            const context = this.hostContext();
            if (context !== undefined) saveForwards(context, this.forwardsText);
          },
          onClose: () => {
            this.showForwards = false;
            this.showSettings = true;
          },
        })
      }
      if (this.showSettings) {
        SettingsPanel({
          settings: this.settings,
          baselineDpi: this.baselineDpi(),
          ruleCount: this.forwardRuleCount(),
          onClose: () => this.closeSettings(),
          onForwards: () => {
            this.showSettings = false;
            this.showForwards = true;
          },
          onRestart: () => this.restartDesktop(),
          onReset: () => this.maintainSession(MaintenanceAction.Reset),
          onLog: () => {
            this.showSettings = false;
            this.showLog = true;
          },
          onPersist: () => this.persistSettings(),
        })
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#000000')
    .onAreaChange((_old: Area, now: Area) => {
      const width = Number(now.width);
      const height = Number(now.height);
      if (!(width > 0 && height > 0)) return;
      const ui = this.getUIContext();
      this.noteHostExtent(ui.vp2px(width), ui.vp2px(height));
    })
  }
}
