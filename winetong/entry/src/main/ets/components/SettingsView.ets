// Persisted display and input preferences and session diagnostics.
import { common } from '@kit.AbilityKit';
import { promptAction } from '@kit.ArkUI';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { listDir, exportFile } from '../service/FileModel';
import { applyKeepScreenOn, CPU_COUNT_OPTIONS, DEFAULT_CPU_COUNT, DEFAULT_DX_ENGINE, DEFAULT_MEMORY_MIB,
  DEFAULT_WINDOWS_SCALE, DX_ENGINE_AUTO, DX_ENGINE_DXVK, DX_ENGINE_WINED3D_GL, DX_ENGINE_WINED3D_VK,
  loadSettings, MEMORY_MIB_OPTIONS, normalizeDxEngine, saveSettings, WINDOWS_SCALE_OPTIONS } from '../service/SettingsStore';
import { ThemeMode, modeFromSettings } from '../service/ThemePlan';
import { applyThemeMode } from '../service/ThemeService';
import { appIdentity } from '../service/SystemInfo';
import { SessionController, SessionPhase } from '../service/SessionController';
import { AddonKind, addonFiles, addonScriptAvailable, addonInstalled, addonFailed,
  clearAddonResult } from '../service/Addons';
import { DEFAULT_TOUCHPAD_SPEED, TOUCHPAD_MIN_SPEED, TOUCHPAD_MAX_SPEED,
  normalizeTouchpadSpeed } from '../service/TouchpadPlan';
import { Breakpoint } from '../styles/Breakpoint';

const DOMAIN: number = 0;
const TAG: string = 'WineTongSettings';

// Stable state token for the log export header ('idle' | 'starting' |
// 'running' | 'failed' | 'ended'). Pure.
export function engineStateKey(phase: SessionPhase): string {
  if (phase === SessionPhase.Desktop) {
    return 'running';
  }
  if (phase === SessionPhase.Failed) {
    return 'failed';
  }
  if (phase === SessionPhase.Ended) {
    return 'ended';
  }
  if (phase === SessionPhase.Idle) {
    return 'idle';
  }
  return 'starting';
}

// Bounded log-file stamp: local time YYYYMMDD-HHmmss. Pure.
export function logStamp(at: Date): string {
  const p = (v: number): string => (v < 10 ? '0' : '') + v;
  return at.getFullYear() + p(at.getMonth() + 1) + p(at.getDate()) +
    '-' + p(at.getHours()) + p(at.getMinutes()) + p(at.getSeconds());
}

@Component
export struct SettingsView {
  // Phase flips and the download-unauthorized flag arrive through the session
  // watcher (first-tier property assignments on the provided controller).
  @Consume bp: Breakpoint;
  @Consume nav: string;
  @Consume @Watch('onSessionEvent') session: SessionController;
  @State private phase: SessionPhase = SessionPhase.Starting;
  @State private keepScreenOn: boolean = false;
  @State private highResolutionMode: boolean = false;
  @State private windowsScale: number = DEFAULT_WINDOWS_SCALE;
  private readonly windowsScaleOptions: SelectOption[] =
    WINDOWS_SCALE_OPTIONS.map((scale: number): SelectOption => ({ value: scale + '%' }));
  @State private cpuCount: number = DEFAULT_CPU_COUNT;
  private readonly cpuCountOptions: SelectOption[] =
    CPU_COUNT_OPTIONS.map((count: number): SelectOption => ({ value: count.toString() }));
  @State private guestMemoryMiB: number = DEFAULT_MEMORY_MIB;
  private readonly memoryOptions: SelectOption[] =
    MEMORY_MIB_OPTIONS.map((mib: number): SelectOption => ({ value: mib + ' MiB' }));
  @State private touchpadByDefault: boolean = true;
  @State private autoShowIme: boolean = false;
  @State private touchpadSpeed: number = DEFAULT_TOUCHPAD_SPEED;
  @State private defaultDxEngine: number = DEFAULT_DX_ENGINE;
  @State private audioEnabled: boolean = false;
  @State private followSystemTheme: boolean = true;
  // The pinned appearance behind the follow toggle (true = dark); only
  // consulted and only rendered while followSystemTheme is off.
  @State private darkPinned: boolean = true;
  // Re-entry guard: one export flow at a time (the same pattern as the
  // files page's importing/exporting).
  @State private exporting: boolean = false;
  // Add-on rows. The guest writes the install script at session start and the
  // script leaves mono.ok/gecko.ok (or .failed) in drive C; the page only
  // reads those files, so the state survives a page or app restart.
  @State private monoInstalled: boolean = false;
  @State private geckoInstalled: boolean = false;
  @State private monoAvailable: boolean = false;
  @State private geckoAvailable: boolean = false;
  // -1 when no add-on install is in flight; otherwise the AddonKind value.
  @State private addonInstalling: number = -1;
  @State private addonFailedKind: number = -1;
  private addonTimer: number = -1;

  aboutToAppear(): void {
    this.phase = this.session.phase;
    const settings = loadSettings(this.hostContext());
    this.keepScreenOn = settings.keepScreenOn;
    this.followSystemTheme = settings.followSystemTheme;
    this.darkPinned = settings.darkPinned;
    this.highResolutionMode = settings.highResolutionMode;
    this.windowsScale = settings.windowsScale;
    this.cpuCount = settings.cpuCount;
    this.guestMemoryMiB = settings.guestMemoryMiB;
    this.touchpadByDefault = settings.touchpadByDefault;
    this.autoShowIme = settings.autoShowIme;
    this.touchpadSpeed = settings.touchpadSpeed;
    this.defaultDxEngine = settings.defaultDxEngine;
    this.audioEnabled = settings.audioEnabled;
    this.refreshAddons();
  }

  aboutToDisappear(): void {
    this.stopAddonTimer();
  }

  private hostContext(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  private onSessionEvent(): void {
    // The session watcher fires on every console tick; the phase comparison
    // bounds the work to actual phase moves.
    if (this.session.phase !== this.phase) {
      this.phase = this.session.phase;
      if (this.phase !== SessionPhase.Desktop && this.addonInstalling >= 0) {
        // The engine behind an in-flight install is gone; the marker files
        // decide the row on the next refresh.
        this.addonInstalling = -1;
        this.stopAddonTimer();
      }
      this.refreshAddons();
    }
  }

  // -- Add-ons -----------------------------------------------------------------

  private refreshAddons(): void {
    const context = this.hostContext();
    this.monoAvailable = addonScriptAvailable(context, AddonKind.Mono);
    this.geckoAvailable = addonScriptAvailable(context, AddonKind.Gecko);
    this.monoInstalled = addonInstalled(context, AddonKind.Mono);
    this.geckoInstalled = addonInstalled(context, AddonKind.Gecko);
  }

  private addonIsInstalled(kind: AddonKind): boolean {
    return kind === AddonKind.Mono ? this.monoInstalled : this.geckoInstalled;
  }

  private addonIsAvailable(kind: AddonKind): boolean {
    return kind === AddonKind.Mono ? this.monoAvailable : this.geckoAvailable;
  }

  private canInstallAddon(kind: AddonKind): boolean {
    return this.phase === SessionPhase.Desktop && this.addonInstalling < 0 &&
      this.addonIsAvailable(kind) && !this.addonIsInstalled(kind);
  }

  private addonStatusText(kind: AddonKind): Resource {
    if (this.addonIsInstalled(kind)) return $r('app.string.addon_installed');
    if (this.addonInstalling === kind) return $r('app.string.addon_installing');
    if (this.addonFailedKind === kind) return $r('app.string.addon_install_failed');
    // The guest writes the scripts at session start, so "missing" only means
    // "this media does not pack the add-on" once the engine is running.
    if (this.phase !== SessionPhase.Desktop) return $r('app.string.addon_requires_engine');
    if (!this.addonIsAvailable(kind)) return $r('app.string.addon_install_unavailable');
    return $r('app.string.addon_not_installed');
  }

  private addonStatusColor(kind: AddonKind): Resource {
    if (this.addonIsInstalled(kind)) return $r('app.color.accent');
    if (this.addonFailedKind === kind) return $r('app.color.danger');
    return $r('app.color.text_secondary');
  }

  private installAddon(kind: AddonKind): void {
    if (!this.canInstallAddon(kind)) return;
    const context = this.hostContext();
    clearAddonResult(context, kind);
    this.addonFailedKind = -1;
    const requestId = this.session.sendLaunch(addonFiles(kind).script, false,
      kind === AddonKind.Mono ? 'Wine Mono' : 'Wine Gecko');
    if (requestId < 0) {
      promptAction.showToast({ message: $r('app.string.addon_install_failed') });
      return;
    }
    this.addonInstalling = kind;
    promptAction.showToast({ message: $r('app.string.addon_install_started') });
    this.startAddonTimer();
  }

  private startAddonTimer(): void {
    if (this.addonTimer >= 0) return;
    this.addonTimer = setInterval(() => {
      this.pollAddons();
    }, 1000);
  }

  private stopAddonTimer(): void {
    if (this.addonTimer < 0) return;
    clearInterval(this.addonTimer);
    this.addonTimer = -1;
  }

  private pollAddons(): void {
    if (this.addonInstalling < 0) {
      this.stopAddonTimer();
      return;
    }
    const kind: AddonKind = this.addonInstalling === AddonKind.Mono ? AddonKind.Mono : AddonKind.Gecko;
    const context = this.hostContext();
    if (addonFailed(context, kind)) {
      this.addonFailedKind = kind;
      this.addonInstalling = -1;
      this.stopAddonTimer();
      this.refreshAddons();
      promptAction.showToast({ message: $r('app.string.addon_install_failed') });
      return;
    }
    if (addonInstalled(context, kind)) {
      this.addonInstalling = -1;
      this.stopAddonTimer();
      this.refreshAddons();
      return;
    }
    if (this.phase !== SessionPhase.Desktop) {
      this.addonInstalling = -1;
      this.stopAddonTimer();
      this.refreshAddons();
    }
  }

  // -- Display toggles ---------------------------------------------------------

  private toggleKeepScreenOn(on: boolean): void {
    if (on === this.keepScreenOn) {
      return; // the toggle echoing its own prop back is not a user action
    }
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.keepScreenOn = on;
    if (!saveSettings(context, settings)) {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
      return;
    }
    this.keepScreenOn = on;
    applyKeepScreenOn(context, on);
  }

  private toggleFollowSystemTheme(on: boolean): void {
    if (on === this.followSystemTheme) {
      return; // the toggle echoing its own prop back is not a user action
    }
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.followSystemTheme = on;
    if (!saveSettings(context, settings)) {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
      return;
    }
    this.followSystemTheme = on;
    // setColorMode rebuilds the tree on a configuration change. The apply can
    // run synchronously here because the toggle binds isOn to @State: the
    // rebuild reads the new value, where a by-value builder parameter would
    // render the stale captured one and echo it straight back — the behavior
    // the removed 50 ms defer used to work around. The echo guard above still
    // drops the rebuild's replayed onChange (measured on device: two onChange
    // events 6 ms apart, off then on).
    this.applyTheme(modeFromSettings(on, this.darkPinned));
  }

  // Pinned-appearance choice (light/dark chips, visible only while the
  // follow toggle is off): persists through the same load-modify-save pass
  // and applies immediately, like the toggle above. The echo guard mirrors
  // the toggle's (a configuration rebuild does not replay Text onClicks,
  // but the same one-user-action rule holds).
  private toggleDarkPinned(dark: boolean): void {
    if (dark === this.darkPinned) {
      return; // the chip echoing its own state back is not a user action
    }
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.darkPinned = dark;
    if (!saveSettings(context, settings)) {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
      return;
    }
    this.darkPinned = dark;
    this.applyTheme(modeFromSettings(settings.followSystemTheme, dark));
  }

  // One apply path for both controls (ThemeService owns the kit call).
  private applyTheme(mode: ThemeMode): void {
    applyThemeMode(this.hostContext(), mode);
  }

  // -- Log export ----------------------------------------------------------------

  // Builds the log file in the cache dir, then hands it to FileModel's
  // export (save picker + chunked copy). The header carries package identity
  // and the session state; the guest console tail is the log body. Nothing
  // from the log renders in the UI — the toasts carry only the outcome.
  private async exportLogs(): Promise<void> {
    if (this.exporting) {
      return;
    }
    this.exporting = true;
    try {
      const context = this.hostContext();
      const path = context.cacheDir + '/winetong-log-' + logStamp(new Date()) + '.txt';
      if (!this.writeLogFile(path, context)) {
        promptAction.showToast({ message: $r('app.string.settings_log_export_failed') });
        return;
      }
      const saved = await exportFile(context, path);
      if (!saved) {
        return; // dialog canceled or the copy failed (already logged by the model)
      }
      try {
        if (fileIo.accessSync(path)) {
          fileIo.unlinkSync(path);
        }
      } catch (_) {
      }
      promptAction.showToast({ message: $r('app.string.settings_log_export_done') });
    } finally {
      this.exporting = false;
    }
  }

  // -- Engine maintenance -------------------------------------------------------

  private canMaintainEngine(): boolean {
    return this.session.canMaintain();
  }

  // The maintenance button explains why it is disabled: a replacement action
  // reports its own progress, a plain engine start reports the boot.
  private maintenanceActionLabel(): Resource {
    if (this.session.maintenance) {
      return $r('app.string.settings_engine_busy');
    }
    if (this.session.phase === SessionPhase.Starting) {
      return $r('app.string.settings_engine_starting');
    }
    return $r('app.string.settings_restart_engine');
  }

  private restartEngine(): void {
    if (!this.canMaintainEngine()) return;
    if (!this.session.restartEngine(this.hostContext())) {
      promptAction.showToast({ message: $r('app.string.settings_engine_action_failed') });
    }
  }

  private confirmResetEngine(): void {
    if (!this.canMaintainEngine()) return;
    AlertDialog.show({
      title: $r('app.string.settings_reset_engine_title'),
      message: $r('app.string.settings_reset_engine_message'),
      primaryButton: {
        value: $r('app.string.settings_reset_engine'),
        action: () => {
          this.resetEngine();
        }
      },
      secondaryButton: {
        value: $r('app.string.dialog_cancel'),
        action: () => {}
      }
    });
  }

  private resetEngine(): void {
    if (!this.canMaintainEngine()) return;
    if (!this.session.resetEngine(this.hostContext())) {
      promptAction.showToast({ message: $r('app.string.settings_engine_action_failed') });
    }
  }

  private writeLogFile(path: string, context: common.UIAbilityContext): boolean {
    const identity = appIdentity(context);
    const lines: string[] = [
      'WineTong session log ' + new Date().toISOString(),
      'bundle=' + identity.bundleName + ' version=' + identity.versionName +
        ' engine=' + identity.engine,
      // Probed at export time: the log must carry the Z channel's state even
      // though no page shows it any more.
      'phase=' + engineStateKey(this.phase) + ' z_granted=' +
        (listDir(this.session.driveZRoot(), '') !== null ? '1' : '0'),
      '--- guest console tail (bounded, oldest first) ---',
      this.session.guestLogText(),
      this.session.diagnosticsText()
    ];
    try {
      const file = fileIo.openSync(path,
        fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
      try {
        fileIo.writeSync(file.fd, lines.join('\n'));
        fileIo.fsyncSync(file.fd);
      } finally {
        fileIo.closeSync(file);
      }
      return true;
    } catch (error) {
      hilog.error(DOMAIN, TAG, 'Log file write failed: %{public}s', JSON.stringify(error));
      return false;
    }
  }

  // -- Builders -------------------------------------------------------------------

  private engineStateLabel(): Resource {
    if (this.phase === SessionPhase.Desktop) {
      return $r('app.string.settings_engine_running');
    }
    if (this.phase === SessionPhase.Failed) {
      return $r('app.string.settings_engine_failed');
    }
    if (this.phase === SessionPhase.Ended) {
      return $r('app.string.settings_engine_ended');
    }
    if (this.phase === SessionPhase.Idle) {
      return $r('app.string.engine_idle_status');
    }
    return $r('app.string.settings_engine_starting');
  }

  private engineStateColor(): Resource {
    if (this.phase === SessionPhase.Desktop) {
      return $r('app.color.state_ok');
    }
    if (this.phase === SessionPhase.Failed) {
      return $r('app.color.danger');
    }
    return $r('app.color.text_secondary');
  }

  @Builder
  diagnosticsCard() {
    Column({ space: 12 }) {
      Row({ space: 8 }) {
        SymbolGlyph($r('sys.symbol.info_circle')).fontSize(18).fontColor([$r('app.color.accent')])
        Text($r('app.string.settings_section_log'))
          .fontSize(16)
          .fontColor($r('app.color.text_primary'))
          .layoutWeight(1)
        Text(this.engineStateLabel())
          .fontSize(12)
          .fontColor(this.engineStateColor())
          .padding({ left: 6, right: 6, top: 1, bottom: 1 })
          .borderRadius(4)
          .border({ width: 1, color: this.engineStateColor() })
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)
      // The C-only note mirrors the boot overlay's line; during a Desktop
      // session it is the only place the state stays visible.
      if (this.session.downloadUnauthorized) {
        Text($r('app.string.download_unauthorized'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
      }
      if (this.session.guestWineReport.length > 0) {
        Text(this.session.guestWineReport)
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
      }
      if (this.phase === SessionPhase.Failed && this.session.failureDetail.length > 0) {
        Text($r('app.string.settings_engine_failure_detail', this.session.failureDetail))
          .fontSize(12)
          .fontColor($r('app.color.danger'))
          .width('100%')
      }
      if (this.phase === SessionPhase.Failed && this.session.processorUnsupported) {
        Text($r('app.string.settings_engine_unsupported_cpu'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
      }
      // A failed stop leaves the worker attached; retrying then cannot start a
      // replacement. Closing the app is the remaining way to clear it, so the
      // hint appears only while the engine is still running.
      if (this.phase === SessionPhase.Failed && this.session.engineRunning()) {
        Text($r('app.string.settings_engine_reopen_hint'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
      }
      if (this.phase === SessionPhase.Failed || this.phase === SessionPhase.Ended) {
        Button(this.phase === SessionPhase.Ended ?
          $r('app.string.desktop_restart') : $r('app.string.retry'))
          .onClick(() => {
            // The Failed overlay's retry, verbatim — startIfNeeded guards
            // against double starts itself.
            this.session.startIfNeeded(this.hostContext());
          })
      }
      Row({ space: 8 }) {
        Button($r('app.string.settings_log_export'), { type: ButtonType.Normal })
          .height(42)
          .fontSize(13)
          .borderRadius(9)
          .backgroundColor($r('app.color.control_background'))
          .fontColor($r('app.color.text_primary'))
          .enabled(!this.exporting)
          .onClick(() => { this.exportLogs(); })
        Button($r('app.string.nav_about'), { type: ButtonType.Normal })
          .height(42)
          .fontSize(13)
          .buttonStyle(ButtonStyleMode.TEXTUAL)
          .fontColor($r('app.color.accent'))
          .onClick(() => { this.nav = 'about'; })
      }
      .width('100%')
    }
    .width('100%')
    .padding(14)
    .borderRadius(12)
    .border({ width: 1, color: $r('app.color.divider') })
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  // Pinned-appearance chips (light/dark), shown only while the follow toggle
  // is off — the same chip shape the library page's filter row uses. The
  // selected chip takes the selected surface; the other stays transparent.
  @Builder
  themeChip(dark: boolean) {
    Text(dark ? $r('app.string.settings_theme_dark') : $r('app.string.settings_theme_light'))
      .fontSize(13)
      .fontColor(this.darkPinned === dark ?
        $r('app.color.text_primary') : $r('app.color.text_secondary'))
      .backgroundColor(this.darkPinned === dark ?
        $r('app.color.selected_background') : Color.Transparent)
      .padding({ left: 12, right: 12, top: 5, bottom: 5 })
      .borderRadius(14)
      .onClick(() => {
        this.toggleDarkPinned(dark);
      })
  }

  private toggleHighResolution(on: boolean): void {
    if (on === this.highResolutionMode) {
      return; // the toggle echoing its own prop back is not a user action
    }
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.highResolutionMode = on;
    if (!saveSettings(context, settings)) {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
      return;
    }
    this.highResolutionMode = on;
  }

  private toggleAudio(on: boolean): void {
    if (on === this.audioEnabled) {
      return; // the toggle echoing its own prop back is not a user action
    }
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.audioEnabled = on;
    if (!saveSettings(context, settings)) {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
      return;
    }
    this.audioEnabled = on;
  }

  private chooseWindowsScale(index: number): void {
    const scale = WINDOWS_SCALE_OPTIONS[index];
    if (scale === undefined || scale === this.windowsScale) return;
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.windowsScale = scale;
    if (saveSettings(context, settings)) {
      this.windowsScale = scale;
    } else {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  private dxEngineValues(): number[] {
    const values: number[] = [DX_ENGINE_AUTO];
    if (this.session.supportedWineRenderers >= 1) values.push(DX_ENGINE_WINED3D_GL);
    if (this.session.supportedWineRenderers >= 2) values.push(DX_ENGINE_WINED3D_VK);
    if (this.session.supportsDXVK) values.push(DX_ENGINE_DXVK);
    return values;
  }

  private dxEngineLabels(): Resource[] {
    const labels: Resource[] = [$r('app.string.settings_dx_auto')];
    if (this.session.supportedWineRenderers >= 1) labels.push($r('app.string.settings_dx_wined3d_gl'));
    if (this.session.supportedWineRenderers >= 2) labels.push($r('app.string.settings_dx_wined3d_vk'));
    if (this.session.supportsDXVK) labels.push($r('app.string.settings_dx_dxvk'));
    return labels;
  }

  private dxEngineOptions(): SelectOption[] {
    return this.dxEngineLabels().map((label: Resource): SelectOption => ({ value: label }));
  }

  private dxEngineIndex(): number {
    const index = this.dxEngineValues().indexOf(this.defaultDxEngine);
    return index >= 0 ? index : 0;
  }

  private chooseDxEngine(index: number): void {
    const values = this.dxEngineValues();
    const engine = values[index];
    if (engine === undefined || engine === this.defaultDxEngine) return;
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.defaultDxEngine = normalizeDxEngine(engine);
    if (saveSettings(context, settings)) {
      this.defaultDxEngine = settings.defaultDxEngine;
    } else {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  private chooseCpuCount(index: number): void {
    const count = CPU_COUNT_OPTIONS[index];
    if (count === undefined || count === this.cpuCount) return;
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.cpuCount = count;
    if (saveSettings(context, settings)) {
      this.cpuCount = count;
    } else {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  private chooseMemory(index: number): void {
    const mib = MEMORY_MIB_OPTIONS[index];
    if (mib === undefined || mib === this.guestMemoryMiB) return;
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.guestMemoryMiB = mib;
    if (saveSettings(context, settings)) {
      this.guestMemoryMiB = mib;
    } else {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  private toggleAutoShowIme(on: boolean): void {
    if (this.autoShowIme === on) return;
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.autoShowIme = on;
    if (saveSettings(context, settings)) {
      this.autoShowIme = on;
    } else {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  private chooseTouchMode(usePad: boolean): void {
    if (this.touchpadByDefault === usePad) return;
    const context = this.hostContext();
    const settings = loadSettings(context);
    settings.touchpadByDefault = usePad;
    if (saveSettings(context, settings)) {
      this.touchpadByDefault = usePad;
    } else {
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  private setTouchpadSpeed(value: number, mode: SliderChangeMode): void {
    this.touchpadSpeed = normalizeTouchpadSpeed(value);
    if (mode !== SliderChangeMode.End && mode !== SliderChangeMode.Click) return;
    const context = this.hostContext();
    const settings = loadSettings(context);
    if (settings.touchpadSpeed === this.touchpadSpeed) return;
    settings.touchpadSpeed = this.touchpadSpeed;
    if (!saveSettings(context, settings)) {
      this.touchpadSpeed = loadSettings(context).touchpadSpeed;
      promptAction.showToast({ message: $r('app.string.settings_save_failed') });
    }
  }

  @Builder
  sectionTitle(icon: Resource, title: Resource) {
    Row({ space: 8 }) {
      SymbolGlyph(icon).fontSize(18).fontColor([$r('app.color.accent')])
      Text(title).fontSize(16).fontWeight(FontWeight.Medium).fontColor($r('app.color.text_primary'))
    }
    .width('100%')
  }

  @Builder
  inputCard() {
    Column({ space: 12 }) {
      this.sectionTitle($r('sys.symbol.hand_draw'), $r('app.string.settings_section_input'))
      Divider().color($r('app.color.divider'))
      Row({ space: 10 }) {
        Column({ space: 4 }) {
          Text($r('app.string.settings_auto_show_ime')).fontSize(15).fontColor($r('app.color.text_primary'))
          Text($r('app.string.settings_auto_show_ime_desc')).fontSize(12).fontColor($r('app.color.text_secondary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        Toggle({ type: ToggleType.Switch, isOn: this.autoShowIme })
          .accessibilityText($r('app.string.settings_auto_show_ime'))
          .onChange((on: boolean) => { this.toggleAutoShowIme(on); })
      }
      .width('100%')
      Row({ space: 10 }) {
        Text($r('app.string.settings_touch_mode'))
          .fontSize(15).fontColor($r('app.color.text_primary')).layoutWeight(1)
        Select([{ value: $r('app.string.settings_touch_direct') }, { value: $r('app.string.desktop_toolbar_touchpad') }])
          .selected(this.touchpadByDefault ? 1 : 0)
          .value(this.touchpadByDefault ? $r('app.string.desktop_toolbar_touchpad') :
            $r('app.string.settings_touch_direct'))
          .onSelect((index: number) => { this.chooseTouchMode(index === 1); })
      }
      .width('100%')
      Row({ space: 8 }) {
        Text($r('app.string.settings_cursor_speed'))
          .fontSize(15).fontColor($r('app.color.text_primary'))
        Slider({ value: this.touchpadSpeed, min: TOUCHPAD_MIN_SPEED, max: TOUCHPAD_MAX_SPEED, step: 0.1 })
          .layoutWeight(1)
          .selectedColor($r('app.color.accent'))
          .accessibilityText($r('app.string.settings_cursor_speed'))
          .onChange((value: number, mode: SliderChangeMode) => { this.setTouchpadSpeed(value, mode); })
        Text(this.touchpadSpeed.toFixed(1) + '×').fontSize(12).fontColor($r('app.color.text_secondary'))
      }
      .width('100%')
    }
    .width('100%')
    .padding(14)
    .borderRadius(12)
    .border({ width: 1, color: $r('app.color.divider') })
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  displayCard() {
    Column({ space: 14 }) {
      this.sectionTitle($r('sys.symbol.rectangle_on_rectangle'), $r('app.string.settings_section_display'))
      Divider().color($r('app.color.divider'))
      Row({ space: 10 }) {
        Column({ space: 4 }) {
          Text($r('app.string.settings_high_resolution')).fontSize(15).fontColor($r('app.color.text_primary'))
          Text($r('app.string.settings_high_resolution_desc')).fontSize(12).fontColor($r('app.color.text_secondary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        Toggle({ type: ToggleType.Switch, isOn: this.highResolutionMode })
          .onChange((value: boolean) => { this.toggleHighResolution(value); })
      }
      .width('100%')
      if (this.highResolutionMode) {
        Row({ space: 10 }) {
          Column({ space: 4 }) {
            Text($r('app.string.settings_windows_scale')).fontSize(15).fontColor($r('app.color.text_primary'))
            Text($r('app.string.settings_windows_scale_desc')).fontSize(12).fontColor($r('app.color.text_secondary'))
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)
          Select(this.windowsScaleOptions)
            .selected(WINDOWS_SCALE_OPTIONS.indexOf(this.windowsScale))
            .value(this.windowsScale + '%')
            .onSelect((index: number) => { this.chooseWindowsScale(index); })
        }
        .width('100%')
      }
      Row({ space: 10 }) {
        Column({ space: 4 }) {
          Text($r('app.string.settings_cpu_count')).fontSize(15).fontColor($r('app.color.text_primary'))
          Text($r('app.string.settings_cpu_count_desc')).fontSize(12).fontColor($r('app.color.text_secondary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        Select(this.cpuCountOptions)
          .selected(CPU_COUNT_OPTIONS.indexOf(this.cpuCount))
          .value(this.cpuCount.toString())
          .onSelect((index: number) => { this.chooseCpuCount(index); })
      }
      .width('100%')
      Row({ space: 10 }) {
        Column({ space: 4 }) {
          Text($r('app.string.settings_memory')).fontSize(15).fontColor($r('app.color.text_primary'))
          Text($r('app.string.settings_memory_desc')).fontSize(12).fontColor($r('app.color.text_secondary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        Select(this.memoryOptions)
          .selected(MEMORY_MIB_OPTIONS.indexOf(this.guestMemoryMiB))
          .value(this.guestMemoryMiB + ' MiB')
          .onSelect((index: number) => { this.chooseMemory(index); })
      }
      .width('100%')
      // The toggles read the state directly (isOn: this.*) instead of taking
      // it as a by-value @Builder parameter: a value param does not observe
      // state changes, and a configuration rebuild (the color-mode apply is
      // one) then resets the toggle to the stale captured value — the device
      // measured that as a second change event flipping the setting back.
      Column({ space: 4 }) {
        Row({ space: 10 }) {
          Text($r('app.string.settings_keep_screen_on'))
            .fontSize(15)
            .fontColor($r('app.color.text_primary'))
            .layoutWeight(1)
          Toggle({ type: ToggleType.Switch, isOn: this.keepScreenOn })
            .onChange((value: boolean) => {
              this.toggleKeepScreenOn(value);
            })
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)
        Text($r('app.string.settings_keep_screen_on_desc'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
      }
      .width('100%')
      Column({ space: 4 }) {
        Row({ space: 10 }) {
          Text($r('app.string.settings_follow_system_theme'))
            .fontSize(15)
            .fontColor($r('app.color.text_primary'))
            .layoutWeight(1)
          Toggle({ type: ToggleType.Switch, isOn: this.followSystemTheme })
            .onChange((value: boolean) => {
              this.toggleFollowSystemTheme(value);
            })
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)
        Text($r('app.string.settings_follow_system_theme_desc'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
        if (!this.followSystemTheme) {
          Row({ space: 8 }) {
            this.themeChip(false)
            this.themeChip(true)
          }
          .width('100%')
          .margin({ top: 2 })
        }
      }
      .width('100%')
    }
    .width('100%')
    .padding(14)
    .borderRadius(12)
    .border({ width: 1, color: $r('app.color.divider') })
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  graphicsCard() {
    Column({ space: 12 }) {
      this.sectionTitle($r('sys.symbol.rectangle_on_rectangle'), $r('app.string.settings_section_graphics'))
      Divider().color($r('app.color.divider'))
      Row({ space: 10 }) {
        Column({ space: 4 }) {
          Text($r('app.string.settings_default_dx_engine'))
            .fontSize(15)
            .fontColor($r('app.color.text_primary'))
          Text($r('app.string.settings_default_dx_engine_desc'))
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        Select(this.dxEngineOptions())
          .selected(this.dxEngineIndex())
          .value(this.dxEngineLabels()[this.dxEngineIndex()])
          .onSelect((index: number) => { this.chooseDxEngine(index); })
      }
      .width('100%')
    }
    .width('100%')
    .padding(14)
    .borderRadius(12)
    .border({ width: 1, color: $r('app.color.divider') })
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  audioCard() {
    Column({ space: 12 }) {
      this.sectionTitle($r('sys.symbol.speaker_wave_2'), $r('app.string.settings_section_audio'))
      Divider().color($r('app.color.divider'))
      Row({ space: 10 }) {
        Column({ space: 4 }) {
          Text($r('app.string.settings_audio_enabled'))
            .fontSize(15)
            .fontColor($r('app.color.text_primary'))
          Text($r('app.string.settings_audio_enabled_desc'))
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        Toggle({ type: ToggleType.Switch, isOn: this.audioEnabled })
          .onChange((value: boolean) => { this.toggleAudio(value); })
      }
      .width('100%')
    }
    .width('100%')
    .padding(14)
    .borderRadius(12)
    .border({ width: 1, color: $r('app.color.divider') })
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  maintenanceCard() {
    Column({ space: 12 }) {
      this.sectionTitle($r('sys.symbol.gearshape'), $r('app.string.settings_section_maintenance'))
      Divider().color($r('app.color.divider'))
      Column({ space: 6 }) {
        Button(this.maintenanceActionLabel(), { type: ButtonType.Normal })
          .width('100%')
          .height(42)
          .borderRadius(9)
          .fontSize(14)
          .backgroundColor($r('app.color.action_primary'))
          .fontColor($r('app.color.action_text'))
          .enabled(this.canMaintainEngine())
          .onClick(() => { this.restartEngine(); })
        Text($r('app.string.settings_restart_engine_desc'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
      }
      .width('100%')
      .alignItems(HorizontalAlign.Start)
      Column({ space: 6 }) {
        Button($r('app.string.settings_reset_engine'), { type: ButtonType.Normal })
          .width('100%')
          .height(42)
          .borderRadius(9)
          .fontSize(14)
          .backgroundColor($r('app.color.action_danger'))
          .fontColor($r('app.color.danger'))
          .enabled(this.canMaintainEngine())
          .onClick(() => { this.confirmResetEngine(); })
        Text($r('app.string.settings_reset_engine_desc'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
      }
      .width('100%')
      .alignItems(HorizontalAlign.Start)
    }
    .width('100%')
    .padding(14)
    .borderRadius(12)
    .border({ width: 1, color: $r('app.color.divider') })
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  addonRow(kind: AddonKind, title: Resource, desc: Resource) {
    Row({ space: 10 }) {
      Column({ space: 4 }) {
        Text(title)
          .fontSize(15)
          .fontColor($r('app.color.text_primary'))
        Text(desc)
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
        Text(this.addonStatusText(kind))
          .fontSize(12)
          .fontColor(this.addonStatusColor(kind))
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)
      if (!this.addonIsInstalled(kind)) {
        Button(this.addonInstalling === kind ?
          $r('app.string.addon_installing') : $r('app.string.addon_install'), { type: ButtonType.Normal })
          .height(32)
          .fontSize(13)
          .backgroundColor($r('app.color.action_primary'))
          .fontColor($r('app.color.action_text'))
          .enabled(this.canInstallAddon(kind))
          .onClick(() => { this.installAddon(kind); })
      }
    }
    .width('100%')
    .alignItems(VerticalAlign.Center)
  }

  @Builder
  addonsCard() {
    Column({ space: 12 }) {
      this.sectionTitle($r('sys.symbol.square_grid_2x2'), $r('app.string.settings_section_addons'))
      Divider().color($r('app.color.divider'))
      this.addonRow(AddonKind.Mono, $r('app.string.addon_mono_title'), $r('app.string.addon_mono_desc'))
      Divider().color($r('app.color.divider'))
      this.addonRow(AddonKind.Gecko, $r('app.string.addon_gecko_title'), $r('app.string.addon_gecko_desc'))
    }
    .width('100%')
    .padding(14)
    .borderRadius(12)
    .border({ width: 1, color: $r('app.color.divider') })
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  build() {
    Scroll() {
      Column({ space: 14 }) {
        if (this.bp === 'lg') {
          Row({ space: 12 }) {
            Column({ space: 12 }) {
              this.displayCard()
              this.graphicsCard()
              this.audioCard()
            }.layoutWeight(1)
            Column({ space: 12 }) {
              this.inputCard()
              this.maintenanceCard()
              this.addonsCard()
              this.diagnosticsCard()
            }.layoutWeight(1)
          }
          .width('100%')
          .alignItems(VerticalAlign.Top)
        } else {
          this.displayCard()
          this.graphicsCard()
          this.audioCard()
          this.inputCard()
          this.maintenanceCard()
          this.addonsCard()
          this.diagnosticsCard()
        }
      }
      .width('100%')
      .padding({ left: 16, right: 16, top: 18, bottom: 18 })
    }
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
    .align(Alignment.Top)
  }
}
