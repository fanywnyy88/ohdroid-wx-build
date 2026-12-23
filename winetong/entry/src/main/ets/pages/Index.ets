// The launcher covers a resident Wine desktop surface. Navigation only changes the launcher.
import { common } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { BootStage, SessionController, SessionPhase } from '../service/SessionController';
import { Breakpoint, breakpointOf } from '../styles/Breakpoint';
import { AppLibraryView, LocateTarget } from '../components/AppLibraryView';
import { DesktopView } from '../components/DesktopView';
import { EngineStartCard } from '../components/EngineStartCard';
import { RunningView } from '../components/RunningView';
import { FilesView } from '../components/FilesView';
import { SettingsView } from '../components/SettingsView';
import { AboutView } from '../components/AboutView';
import { applyKeepScreenOn, loadSettings } from '../service/SettingsStore';

type NavTarget = 'library' | 'running' | 'files' | 'settings' | 'about';

interface NavItem {
  target: NavTarget;
  label: Resource;
  icon: Resource;
}

const RAIL_WIDTH_VP: number = 160;
const BOTTOM_BAR_HEIGHT_VP: number = 56;

@Entry
@Component
struct Index {
  @Provide nav: NavTarget = 'library';
  @Provide @Watch('onSessionChange') session: SessionController = new SessionController();
  // Default sm (bottom bar): the safe flash on a first narrow frame; the
  // first onAreaChange callback corrects wide windows immediately.
  @Provide bp: Breakpoint = 'sm';
  // The desktop is an independent branch over the session: the shell covers
  // the guest surface while the launcher is active and steps aside while the
  // desktop is active.
  @Provide @Watch('onDesktopVisibility') desktopActive: boolean = false;
  @State private desktopVisited: boolean = false;
  private systemBars: Promise<void> = Promise.resolve();
  // Last phase observed by the startup wake lock. A foreground start keeps
  // the panel awake; once the session leaves Starting the user's stored
  // keep-screen-on setting is applied again.
  private wakePhase: SessionPhase = SessionPhase.Idle;
  // Locate hand-off to the files page: a page fills this before switching
  // nav to 'files' (an empty relativeDir means the drive root); the files
  // page reads it on entry, reveals the directory (and the named entry when
  // present) and clears it.
  @Provide filesLocate: LocateTarget | null = null;
  // Page-edge signals for the desktop view: the component cannot observe
  // page visibility itself, so the container bumps the release serial when
  // the page hides and the repaint serial when it is shown again. Serials
  // (not booleans) so repeated edges still deliver.
  @Provide inputReleaseSerial: number = 0;
  @Provide desktopRepaintSerial: number = 0;
  private readonly navItems: NavItem[] = [
    { target: 'library', label: $r('app.string.nav_library'), icon: $r('sys.symbol.square_grid_2x2') },
    { target: 'running', label: $r('app.string.nav_running'), icon: $r('sys.symbol.list_bullet') },
    { target: 'files', label: $r('app.string.nav_files'), icon: $r('sys.symbol.folder') },
    { target: 'settings', label: $r('app.string.nav_settings'), icon: $r('sys.symbol.gearshape') }
  ];

  onPageHide(): void {
    // Release the guest input through the desktop view (it also drops its
    // pointer anchor and keyboard press state with this edge).
    this.inputReleaseSerial += 1;
    this.session.noteLifecycle('background');
  }

  onPageShow(): void {
    // One forced full frame when the page is visible again.
    this.desktopRepaintSerial += 1;
    this.session.noteLifecycle('foreground');
  }

  onBackPressed(): boolean {
    if (this.desktopActive) {
      this.desktopActive = false;
      return true;
    }
    if (this.nav === 'about') {
      this.nav = 'settings';
      return true;
    }
    return false;
  }

  aboutToAppear(): void {
    this.syncStartupWakeLock();
  }

  private onSessionChange(): void {
    if (this.desktopActive && this.session.phase !== SessionPhase.Desktop) {
      this.desktopActive = false;
    }
    this.syncStartupWakeLock();
  }

  private syncStartupWakeLock(): void {
    const phase = this.session.phase;
    if (phase === this.wakePhase) return;
    const previous = this.wakePhase;
    this.wakePhase = phase;
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    if (phase === SessionPhase.Starting) {
      applyKeepScreenOn(context, true);
    } else if (previous === SessionPhase.Starting) {
      applyKeepScreenOn(context, loadSettings(context).keepScreenOn);
    }
  }

  private onDesktopVisibility(): void {
    const desktop = this.desktopActive;
    if (desktop) this.desktopVisited = true;
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    // Serialize requests so a rapid round trip leaves the bars in the current mode.
    this.systemBars = this.systemBars.then(async () => {
      if (this.desktopActive !== desktop) return;
      const win = await window.getLastWindow(context);
      if (this.desktopActive !== desktop) return;
      // Same order as WineHua's immersive switch: system bars first, then the
      // navigation indicator, then the full-screen layout. One unsupported
      // step must not leave the window half-switched.
      try {
        await win.setWindowSystemBarEnable(desktop ? [] : ['status', 'navigation']);
      } catch (error) {
        hilog.warn(0, 'WineTong', 'Cannot change system bars %{public}s', JSON.stringify(error));
      }
      if (this.desktopActive !== desktop) return;
      try {
        await win.setSpecificSystemBarEnabled('navigationIndicator', !desktop);
      } catch (error) {
        hilog.warn(0, 'WineTong', 'Cannot change navigation indicator %{public}s', JSON.stringify(error));
      }
      if (this.desktopActive !== desktop) return;
      await win.setWindowLayoutFullScreen(desktop);
    }).catch((error: Error) => {
      hilog.warn(0, 'WineTong', 'Cannot change desktop window mode %{public}s', error.message);
    });
  }

  @Builder
  currentPage() {
    // Before the first start of this launch (fresh install) the content tabs
    // show one start card; the pages themselves mount once a session exists.
    if (this.nav === 'library') {
      if (this.session.phase === SessionPhase.Idle) {
        EngineStartCard()
      } else {
        AppLibraryView()
      }
    } else if (this.nav === 'running') {
      if (this.session.phase === SessionPhase.Idle) {
        EngineStartCard()
      } else {
        RunningView()
      }
    } else if (this.nav === 'files') {
      if (this.session.phase === SessionPhase.Idle) {
        EngineStartCard()
      } else {
        FilesView()
      }
    } else if (this.nav === 'settings') {
      SettingsView()
    } else {
      Column() {
        Button($r('app.string.nav_settings'), { type: ButtonType.Normal })
          .buttonStyle(ButtonStyleMode.TEXTUAL)
          .fontColor($r('app.color.accent'))
          .height(44)
          .margin({ left: 16, top: 8 })
          .onClick(() => { this.nav = 'settings'; })
        Column() {
          AboutView()
        }.layoutWeight(1).width('100%')
      }
      .width('100%')
      .height('100%')
      .alignItems(HorizontalAlign.Start)
    }
  }

  @Builder
  navigation() {
    Flex({ direction: this.bp === 'sm' ? FlexDirection.Row : FlexDirection.Column }) {
      ForEach(this.navItems, (item: NavItem) => {
        Button({ type: ButtonType.Normal }) {
          Flex({
            direction: this.bp === 'sm' ? FlexDirection.Column : FlexDirection.Row,
            alignItems: ItemAlign.Center,
            justifyContent: this.bp === 'sm' ? FlexAlign.Center : FlexAlign.Start
          }) {
            SymbolGlyph(item.icon)
              .fontSize(20)
              .fontColor([this.nav === item.target ? $r('app.color.accent') : $r('app.color.text_secondary')])
              .margin(this.bp === 'sm' ? { bottom: 3 } : { right: 10 })
            Text(item.label)
              .fontSize(this.bp === 'sm' ? 12 : 14)
              .fontWeight(this.nav === item.target ? FontWeight.Medium : FontWeight.Regular)
              .fontColor(this.nav === item.target ? $r('app.color.text_primary') : $r('app.color.text_secondary'))
              .maxLines(1)
          }
          .width('100%')
          .height('100%')
          .padding({ left: this.bp === 'sm' ? 0 : 12 })
        }
        .layoutWeight(this.bp === 'sm' ? 1 : 0)
        .width(this.bp === 'sm' ? 0 : '100%')
        .height(this.bp === 'sm' ? 48 : 44)
        .margin(this.bp === 'sm' ? { left: 2, right: 2 } : { bottom: 5 })
        .padding(0)
        .borderRadius(8)
        .backgroundColor(this.nav === item.target ? $r('app.color.selected_background') : Color.Transparent)
        .accessibilityText(item.label)
        .accessibilitySelected(this.nav === item.target)
        .onClick(() => { this.nav = item.target; })
      }, (item: NavItem): string => item.target)
    }
    .width(this.bp === 'sm' ? '100%' : RAIL_WIDTH_VP)
    .height(this.bp === 'sm' ? BOTTOM_BAR_HEIGHT_VP : '100%')
    .padding(this.bp === 'sm' ? { left: 8, right: 8, top: 4 } : { left: 10, right: 10, top: 16 })
    .backgroundColor($r('app.color.panel_background'))
    .border({ width: this.bp === 'sm' ? { top: 1 } : { right: 1 }, color: $r('app.color.divider') })
  }

  // The session state stays in the title bar on every tab: the running/exit
  // transition is global, not a property of the library page.
  private statusVisible(): boolean {
    return true;
  }

  @Builder
  launcherHeader() {
    Row({ space: 10 }) {
      if (this.bp !== 'sm' || !this.statusVisible()) {
        Text('W')
          .width(32)
          .height(32)
          .textAlign(TextAlign.Center)
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.accent'))
          .backgroundColor($r('app.color.selected_background'))
          .border({ width: 1, color: $r('app.color.divider') })
          .borderRadius(9)
        Text($r('app.string.app_name'))
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .maxLines(1)
      }
      if (this.statusVisible()) {
        Row() {
          this.sessionStatus()
        }
        .layoutWeight(this.bp === 'sm' ? 1 : 0)
        .margin({ left: this.bp === 'sm' ? 0 : 12 })
      }
      Blank()
      Button({ type: ButtonType.Normal }) {
        Row({ space: 7 }) {
          SymbolGlyph($r('sys.symbol.rectangle_on_rectangle'))
            .fontSize(19)
            .fontColor([$r('app.color.text_primary')])
          Text(this.desktopVisited ?
            $r('app.string.desktop_resume') : $r('app.string.desktop_open'))
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
            .maxLines(1)
        }
      }
      .height(42)
      .padding({ left: 11, right: 11 })
      .borderRadius(9)
      .border({ width: 1, color: $r('app.color.divider') })
      .backgroundColor($r('app.color.control_background'))
      .enabled(this.session.phase === SessionPhase.Desktop)
      .onClick(() => { this.desktopActive = true; })
    }
    .width('100%')
    .height(this.bp === 'sm' ? 48 : 56)
    .alignItems(VerticalAlign.Center)
    .padding({ left: this.bp === 'sm' ? 16 : 22, right: this.bp === 'sm' ? 16 : 22 })
    .backgroundColor($r('app.color.window_background'))
    .border({ width: { bottom: 1 }, color: $r('app.color.divider') })
  }

  @Builder
  sessionStatus() {
    Row({ space: 8 }) {
      if (this.session.phase === SessionPhase.Starting) {
        LoadingProgress()
          .width(18)
          .height(18)
          .color($r('app.color.accent'))
      } else {
        Circle({ width: 8, height: 8 })
          .fill(this.session.phase === SessionPhase.Desktop ? $r('app.color.state_ok') :
            this.session.phase === SessionPhase.Failed ? $r('app.color.danger') : $r('app.color.text_secondary'))
      }
      Column({ space: 3 }) {
        Text(this.session.phase === SessionPhase.Desktop ? $r('app.string.desktop_ready') :
          this.session.phase === SessionPhase.Starting ? $r('app.string.starting') :
          this.session.phase === SessionPhase.Ended ? $r('app.string.desktop_ended') :
          this.session.phase === SessionPhase.Idle ? $r('app.string.engine_idle_status') : $r('app.string.failed'))
          .fontSize(13)
          .fontColor($r('app.color.text_primary'))
        if (this.session.downloadUnauthorized) {
          Text($r('app.string.download_unauthorized'))
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
        }
      }
      .alignItems(HorizontalAlign.Start)
      if (this.session.phase === SessionPhase.Failed) {
        Button($r('app.string.retry'), { type: ButtonType.Normal })
          .buttonStyle(ButtonStyleMode.TEXTUAL)
          .height(32)
          .fontSize(13)
          .fontColor($r('app.color.accent'))
          .onClick(() => {
            this.session.startIfNeeded(this.getUIContext().getHostContext() as common.UIAbilityContext);
          })
      } else if (this.session.phase === SessionPhase.Ended) {
        Button($r('app.string.desktop_restart'), { type: ButtonType.Normal })
          .buttonStyle(ButtonStyleMode.TEXTUAL)
          .height(32)
          .fontSize(13)
          .fontColor($r('app.color.accent'))
          .onClick(() => {
            this.session.startIfNeeded(this.getUIContext().getHostContext() as common.UIAbilityContext);
          })
      }
    }
    .height(44)
    .alignItems(VerticalAlign.Center)
  }

  private bootStageLabel(): Resource {
    if (this.session.bootStage === BootStage.Linux) return $r('app.string.startup_stage_linux');
    if (this.session.bootStage === BootStage.Wine) return $r('app.string.startup_stage_wine');
    if (this.session.bootStage === BootStage.Desktop) return $r('app.string.startup_stage_desktop');
    return $r('app.string.startup_stage_disk');
  }

  private bootStepLabel(index: number): Resource {
    if (index === 1) return $r('app.string.startup_step_session');
    if (index === 2) return $r('app.string.startup_step_wine');
    if (index === 3) return $r('app.string.startup_step_desktop');
    return $r('app.string.startup_step_prepare');
  }

  private bootStepReached(index: number): boolean {
    return index <= this.session.bootStage;
  }

  @Builder
  bootStep(index: number) {
    Column({ space: 8 }) {
      Circle({ width: 12, height: 12 })
        .fill(this.bootStepReached(index) ? $r('app.color.accent') : $r('app.color.divider'))
      Text(this.bootStepLabel(index))
        .fontSize(12)
        .fontColor(this.bootStepReached(index) ?
          $r('app.color.text_primary') : $r('app.color.text_secondary'))
    }
  }

  // Every start dims the launcher and shows one compact card, so the wait is
  // impossible to miss without adding a second bar under the title bar. The
  // card carries the longer explanation only on the first boot / reset.
  @Builder
  startupOverlay() {
    Stack() {
      Column()
        .width('100%')
        .height('100%')
        .backgroundColor($r('app.color.overlay_mask'))
      Column({ space: 0 }) {
        LoadingProgress()
          .width(38)
          .height(38)
          .color($r('app.color.accent'))
        Text(this.session.firstBoot ?
          $r('app.string.startup_first_title') : $r('app.string.startup_title'))
          .fontSize(20)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.text_primary'))
          .margin({ top: 16 })
        Text(this.bootStageLabel())
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .margin({ top: 6 })
        Row() {
          this.bootStep(0)
          Divider()
            .width(26)
            .color(this.bootStepReached(1) ? $r('app.color.accent') : $r('app.color.divider'))
            .margin({ left: 8, right: 8, top: 5 })
          this.bootStep(1)
          Divider()
            .width(26)
            .color(this.bootStepReached(2) ? $r('app.color.accent') : $r('app.color.divider'))
            .margin({ left: 8, right: 8, top: 5 })
          this.bootStep(2)
          Divider()
            .width(26)
            .color(this.bootStepReached(3) ? $r('app.color.accent') : $r('app.color.divider'))
            .margin({ left: 8, right: 8, top: 5 })
          this.bootStep(3)
        }
        .alignItems(VerticalAlign.Top)
        .margin({ top: 22 })
        Text(this.session.firstBoot ?
          $r('app.string.startup_first_desc') : $r('app.string.startup_desc'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .textAlign(TextAlign.Center)
          .width('100%')
          .margin({ top: 20 })
      }
      .width('84%')
      .constraintSize({ maxWidth: 380 })
      .padding(24)
      .borderRadius(18)
      .backgroundColor($r('app.color.card_background'))
      .shadow({ radius: 20, color: $r('app.color.shadow'), offsetX: 0, offsetY: 8 })
    }
    .width('100%')
    .height('100%')
    .hitTestBehavior(HitTestMode.Block)
  }

  @Builder
  launcherShell() {
    Column() {
      this.launcherHeader()
      Stack() {
        Flex({ direction: this.bp === 'sm' ? FlexDirection.Column : FlexDirection.RowReverse }) {
          Column() {
            Column() {
              this.currentPage()
            }
            .width('100%')
            .layoutWeight(1)
          }
          .layoutWeight(1)
          .width(this.bp === 'sm' ? '100%' : 0)
          .height(this.bp === 'sm' ? 0 : '100%')
          this.navigation()
        }
        .width('100%')
        .height('100%')
        // Background starts (a launch with the guest image already on disk)
        // keep the launcher usable; the title bar carries the progress.
        if (this.session.phase === SessionPhase.Starting && !this.session.backgroundStart) {
          this.startupOverlay()
        }
      }
      .layoutWeight(1)
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .backgroundColor($r('app.color.window_background'))
    .visibility(this.desktopActive ? Visibility.Hidden : Visibility.Visible)
    .hitTestBehavior(this.desktopActive ? HitTestMode.None : HitTestMode.Default)
  }

  build() {
    Stack() {
      // Desktop branch (components/DesktopView.ets): first child, so it is
      // the Stack bottom layer for the whole page lifetime. The guest
      // surface stays mounted under the launcher shell, so the session keeps
      // presenting while the launcher pages are up.
      DesktopView()
      this.launcherShell()
    }
    .width('100%')
    .height('100%')
    .backgroundColor($r('app.color.window_background'))
    .onAreaChange((_oldValue: Area, newValue: Area) => {
      this.bp = breakpointOf(newValue.width as number);
    })
  }
}
