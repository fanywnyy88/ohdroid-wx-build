// SPDX-License-Identifier: GPL-2.0-or-later
// The product shell: one XComponent under four phase screens and the sheets.
// Android starts only when Home's Start is pressed; the first guest frame
// ends the boot screen. Sheets cover the running guest without stopping it.
import { common } from '@kit.AbilityKit';
import { display, window } from '@kit.ArkUI';
import { deviceInfo } from '@kit.BasicServicesKit';
import { pointer } from '@kit.InputKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { Phase, SessionModel, TouchKind } from '../model/SessionModel';
import { phoneCutoutInsets, readPhoneScreenArea, ScreenInsets } from '../model/PhoneScreenArea';
import { HomeView } from '../components/HomeView';
import { BootView } from '../components/BootView';
import { SideKeys } from '../components/SideKeys';
import { EndView } from '../components/EndView';
import { SettingsDestination, SettingsSheet } from '../components/SettingsSheet';
import { GuestFilesSheet } from '../components/GuestFilesSheet';
import { ConsoleSheet } from '../components/ConsoleSheet';
import { AboutSheet } from '../components/AboutSheet';
import { SnapshotsSheet } from '../components/SnapshotsSheet';
import { StatsPill } from '../components/StatsPill';
import { GuestProvisioner } from '../model/GuestProvisioner';
import { NoticeCard, Theme } from '../components/ProductUI';

class DesktopSurface extends XComponentController {
  id: string = '';
  width: number = 0;
  height: number = 0;
  onGeometry: (id: string, width: number, height: number) => void = () => {};
  onDestroyed: (id: string) => void = () => {};

  onSurfaceCreated(id: string): void {
    const rect = this.getXComponentSurfaceRect();
    this.apply(id, rect.surfaceWidth, rect.surfaceHeight);
  }

  onSurfaceChanged(id: string, rect: SurfaceRect): void {
    this.apply(id, rect.surfaceWidth, rect.surfaceHeight);
  }

  onSurfaceDestroyed(id: string): void {
    if (this.id === id) {
      this.id = '';
      this.onDestroyed(id);
    }
  }

  private apply(id: string, width: number, height: number): void {
    this.id = id;
    this.width = width;
    this.height = height;
    this.onGeometry(id, width, height);
  }
}

@Entry
@Component
struct Index {
  @State private model: SessionModel = new SessionModel();
  @State private phase: Phase = Phase.Home;
  // Keep the panel in the page so it observes the same state as the guest.
  @State private panel: SettingsDestination = SettingsDestination.None;
  // Entry gate: the app opens on a password screen; the guest UI is only
  // revealed after the correct password (set on first use) is entered.
  @State private locked: boolean = true;
  @State private hasAccessPassword: boolean = false;
  private savedAccessPassword: string = '';
  @State private lockPassword: string = '';
  @State private lockConfirm: string = '';
  @State private lockError: string = '';
  @State private bootLogTail: string = '';
  @State private consoleOpen: boolean = false;
  @State private viewHeight: number = 0;
  // Settings are written inside SessionModel's methods, which the sheet's
  // @ObjectLink does not hear; a change of this counter rebuilds Home, which
  // then reads the model afresh.
  @State private settingsRevision: number = 0;
  private surface: DesktopSurface = new DesktopSurface();
  private uiPoll: number = -1;
  // -1 unknown, 0 windowed, 1 immersive; the Android display is the only
  // screen that takes the whole window.
  private immersive: number = -1;
  // On a 2in1 the running session is maximized immersive: the title bar and
  // the dock hide, and the side keys offer the way back out.
  @State private fullscreen: boolean = false;
  private pcWindow: boolean = deviceInfo.deviceType === deviceInfo.DeviceTypes.TYPE_2IN1;
  private phoneWindow: boolean = deviceInfo.deviceType === deviceInfo.DeviceTypes.TYPE_PHONE;
  // A tablet owns no fold state, so it follows the host rotation the way a
  // phone does while it is expanded: the guest is locked to the host turn and
  // the presenter applies that turn. A 2in1 stays a desktop and never rotates.
  private rotatingWindow: boolean = this.phoneWindow ||
    deviceInfo.deviceType === deviceInfo.DeviceTypes.TYPE_TABLET;
  @State private phoneInsets: ScreenInsets = new ScreenInsets();
  private phoneDisplayWindow?: window.Window;
  private phoneAreaUpdate: number = -1;
  private phoneAreaRevision: number = 0;
  private phoneAreaRun: number = 0;
  private appliedPhoneArea: string = 'off';
  private phoneAreaQueue: Promise<void> = Promise.resolve();
  private rotationSyncUpdate: number = -1;
  private readonly onDisplayChange = (_id: number): void => {
    this.model.refreshDisplayRotation();
    this.schedulePhoneAreaUpdate();
    this.scheduleRotationSync();
  };
  private readonly onFoldStatusChange = (_status: display.FoldStatus): void => { this.schedulePhoneAreaUpdate(); };
  // Where the pointer last was, in vp. The guest cursor follows the host
  // pointer's displacement from this anchor; entering the picture aligns the
  // two first.
  private pointerSet: boolean = false;
  private pointerX: number = 0;
  private pointerY: number = 0;
  // The running guest draws Android's own pointer inside the surface. While the
  // system pointer is over that surface the window cursor must be hidden;
  // over host overlays, outside the surface, or off the page it is restored.
  private pageVisible: boolean = true;
  private pointerOverDesktop: boolean = false;
  private systemPointerHidden: boolean = false;
  private systemPointerInitialized: boolean = false;

  aboutToAppear(): void {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    if (context !== undefined) this.model.attach(context);
    this.bootLogTail = this.model.lastBootLog;
    this.savedAccessPassword = this.model.accessPassword();
    this.hasAccessPassword = this.savedAccessPassword.length > 0;
    this.surface.onGeometry = (id: string, width: number, height: number) => {
      this.model.setSurface(id, width, height);
    };
    this.surface.onDestroyed = (id: string) => {
      this.model.clearSurface(id);
    };
    this.model.beginPolling();
    if (this.rotatingWindow) display.on('change', this.onDisplayChange);
    if (this.phoneWindow && display.isFoldable()) display.on('foldStatusChange', this.onFoldStatusChange);
    this.applyWindowMode(false);
    // The phase decides which screen is mounted; mirror the observed model
    // into the page's own state so a phase change always rebuilds the tree.
    this.uiPoll = setInterval(() => {
      if (this.phase !== this.model.phase) {
        this.phase = this.model.phase;
        // A new session's cursor starts from its own position; the old
        // pointer anchor would turn the first movement into a jump.
        if (this.phase !== Phase.Running) this.pointerSet = false;
        this.applyWindowMode(this.phase === Phase.Running || (this.phoneWindow && this.phase === Phase.Booting));
        if (this.phase === Phase.Running) {
          this.schedulePhoneAreaUpdate();
          this.scheduleRotationSync();
        }
        this.updateSystemPointer();
        // Settings belongs to the session that opened it: an end (stopped,
        // shut down or failed) brings the screen that reports it, not the
        // panel left on top of it.
        if ((this.phase === Phase.Ended || this.phase === Phase.Home) && this.panel !== SettingsDestination.None) {
          this.closeSheet();
        }
        if (this.phase === Phase.Ended && this.consoleOpen) {
          this.consoleOpen = false;
          this.model.closeConsole();
        }
      }
    }, 50);
  }

  aboutToDisappear(): void {
    if (this.uiPoll >= 0) clearInterval(this.uiPoll);
    if (this.rotatingWindow) display.off('change', this.onDisplayChange);
    if (this.phoneWindow && display.isFoldable()) display.off('foldStatusChange', this.onFoldStatusChange);
    this.resetPhoneArea();
    this.model.shutdown();
  }

  // The guest's vibrator plays only while the App is in front, and the
  // channel is held only then.
  onPageShow(): void {
    this.model.setForeground(true);
    this.pageVisible = true;
    this.updateSystemPointer();
    this.schedulePhoneAreaUpdate();
  }

  onPageHide(): void {
    this.model.setForeground(false);
    this.pageVisible = false;
    this.updateSystemPointer();
  }

  onBackPress(): boolean {
    if (this.panel === SettingsDestination.GuestFiles) {
      if (!this.model.guestTools.listing && !this.model.guestTools.working) {
        if (this.model.guestTools.atRoot()) this.openSheet(SettingsDestination.Session);
        else this.model.guestTools.parent();
      }
      return true;
    }
    if (this.panel !== SettingsDestination.None) {
      this.closeSheet();
      return true;
    }
    if (this.model.phase === Phase.Running) {
      this.openSheet(SettingsDestination.Session);
      return true;
    }
    return this.model.phase === Phase.Booting;
  }

  // The guest takes the whole window. The phone enters that mode while
  // booting so Android can start with the real size of the display.
  // On a 2in1 the running session enters immersive maximize: it covers the
  // screen, the title bar and dock hide, and hovering the screen edges does
  // not bring them back over the guest.
  private applyWindowMode(immersive: boolean): void {
    const want = immersive ? 1 : 0;
    if (this.immersive === want) return;
    this.immersive = want;
    this.fullscreen = immersive;
    if (!immersive) this.resetPhoneArea();
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    if (context === undefined) return;
    window.getLastWindow(context).then((main: window.Window) => {
      main.setSpecificSystemBarEnabled('status', !immersive)
        .then(() => main.setSpecificSystemBarEnabled('navigation', !immersive))
        .then(() => main.setSpecificSystemBarEnabled('navigationIndicator', !immersive))
        .then(() => main.setWindowLayoutFullScreen(immersive))
        .then(() => this.applyPcWindowMode(main, immersive))
        .then(() => {
          if (this.phoneWindow && immersive && this.immersive === want) {
            this.phoneDisplayWindow = main;
            this.schedulePhoneAreaUpdate();
          }
        })
        .catch((err: Error) => {
          hilog.warn(0x0000, 'Ohdroid', 'Cannot set the window mode: %{public}s',
            JSON.stringify(err));
        });
    }).catch((err: Error) => {
      hilog.warn(0x0000, 'Ohdroid', 'Cannot get the main window: %{public}s', JSON.stringify(err));
    });
  }

  private resetPhoneArea(): void {
    if (this.phoneAreaUpdate >= 0) clearTimeout(this.phoneAreaUpdate);
    this.phoneAreaUpdate = -1;
    this.phoneAreaRun += 1;
    this.phoneDisplayWindow = undefined;
    this.phoneInsets = new ScreenInsets();
    this.appliedPhoneArea = 'off';
  }

  private schedulePhoneAreaUpdate(): void {
    const main = this.phoneDisplayWindow;
    if (main === undefined || this.phase !== Phase.Running) return;
    const revision = ++this.phoneAreaRevision;
    const run = this.phoneAreaRun;
    if (this.phoneAreaUpdate >= 0) clearTimeout(this.phoneAreaUpdate);
    this.phoneAreaUpdate = setTimeout(() => {
      this.phoneAreaUpdate = -1;
      void this.updatePhoneArea(main, run, revision);
    }, 150);
  }

  // A tablet has no fold events to piggyback on: its rotation sync runs from
  // the display changes and from the moment a session starts running. The
  // phone keeps its own path through the phone area update.
  private scheduleRotationSync(): void {
    if (!this.rotatingWindow || this.phoneWindow || this.pcWindow) return;
    if (this.rotationSyncUpdate >= 0) clearTimeout(this.rotationSyncUpdate);
    this.rotationSyncUpdate = setTimeout(() => {
      this.rotationSyncUpdate = -1;
      void this.model.updateFoldRotation(true);
    }, 150);
  }

  private async updatePhoneArea(main: window.Window, run: number, revision: number): Promise<void> {
    try {
      const fallback = phoneCutoutInsets(main);
      const area = await readPhoneScreenArea(main, fallback);
      const foldStatus = display.isFoldable() ? display.getFoldStatus() : display.FoldStatus.FOLD_STATUS_UNKNOWN;
      if (run !== this.phoneAreaRun || revision !== this.phoneAreaRevision) return;
      this.phoneAreaQueue = this.phoneAreaQueue.then(async () => {
        if (run !== this.phoneAreaRun || revision !== this.phoneAreaRevision) return;
        if (foldStatus !== display.FoldStatus.FOLD_STATUS_UNKNOWN) {
          await this.model.updateFoldRotation(foldStatus !== display.FoldStatus.FOLD_STATUS_FOLDED);
          if (run !== this.phoneAreaRun || revision !== this.phoneAreaRevision) return;
        }
        // Verify the portrait cutout at the full display extent. Applying the
        // host's fallback first changes the mode the guest helper examines.
        this.phoneInsets = area.body === 'off' ? area.fallback : new ScreenInsets();
        if (area.body === this.appliedPhoneArea) return;
        const applied = await this.model.updateDisplayEdges(area.body,
          () => run === this.phoneAreaRun && revision === this.phoneAreaRevision);
        if (run !== this.phoneAreaRun) return;
        this.appliedPhoneArea = applied ? area.body : '';
        if (!applied && revision === this.phoneAreaRevision) {
          this.phoneInsets = area.fallback;
        }
      });
    } catch (err) {
      hilog.warn(0, 'Ohdroid', 'cannot read the phone screen area: %{public}s', JSON.stringify(err));
    }
  }

  // pcWindow reports an outstanding recover; the maximize and the recover
  // both resolve to the floating window's previous size and position.
  private applyPcWindowMode(main: window.Window, immersive: boolean): Promise<void> {
    if (!this.pcWindow) return Promise.resolve();
    const op = immersive ?
      main.maximize(window.MaximizePresentation.ENTER_IMMERSIVE_DISABLE_TITLE_AND_DOCK_HOVER) :
      main.recover();
    return op.then(() => {
      hilog.info(0x0000, 'Ohdroid', 'PC window %{public}s', immersive ? 'immersive' : 'recovered');
    }).catch((err: Error) => {
      hilog.warn(0x0000, 'Ohdroid', 'Cannot set the PC window mode: %{public}s', JSON.stringify(err));
    });
  }

  private toggleFullscreen(): void {
    if (this.model.phase !== Phase.Running) return;
    this.applyWindowMode(this.immersive !== 1);
  }

  build() {
    Stack({ alignContent: Alignment.TopEnd }) {
      if (this.phase !== Phase.Home) {
        Stack() {
          XComponent({ type: XComponentType.SURFACE, controller: this.surface })
            .width('100%')
            .height('100%')
            .backgroundColor('#000000')
            .onTouch((event: TouchEvent) => this.handleTouch(event))
            .onMouse((event: MouseEvent) => this.handleMouse(event))
            .onHover((isHover: boolean, event: HoverEvent) => {
              this.pointerOverDesktop = isHover;
              if (isHover) this.enterGuest(event.x ?? 0, event.y ?? 0);
              this.updateSystemPointer();
            })
            .onAxisEvent((event: AxisEvent) => {
              if (this.model.phase !== Phase.Running) return;
              if (event.action !== AxisAction.UPDATE && event.action !== AxisAction.BEGIN) return;
              // The wheel turns toward the viewer; REL_WHEEL is positive away.
              const horizontal = Math.sign(event.getHorizontalAxisValue());
              const vertical = -Math.sign(event.getVerticalAxisValue());
              if (horizontal !== 0 || vertical !== 0) this.model.wheel(horizontal, vertical);
            })
        }
        .width('100%')
        .height('100%')
        .padding({
          top: this.getUIContext().px2vp(this.phoneInsets.top),
          right: this.getUIContext().px2vp(this.phoneInsets.right),
          bottom: this.getUIContext().px2vp(this.phoneInsets.bottom),
          left: this.getUIContext().px2vp(this.phoneInsets.left),
        })
      }

      if (this.phase === Phase.Home) {
        HomeView({
          model: this.model,
          revision: this.settingsRevision,
          onStart: () => {
            const problem = this.model.startProblem();
            if (problem.length > 0) {
              AlertDialog.show({
                title: '空间不足',
                message: problem,
                autoCancel: true,
                primaryButton: { value: '好', action: () => {} },
              });
              return;
            }
            this.model.start();
          },
          onEditProcessorMemory: () => this.openSheet(SettingsDestination.ProcessorMemory),
          onEditInterfaceSize: () => this.openSheet(SettingsDestination.InterfaceSize),
          onEditStorage: () => this.openSheet(SettingsDestination.Storage),
          onSnapshots: () => this.openSheet(SettingsDestination.Snapshots),
          onAbout: () => this.openSheet(SettingsDestination.About),
          onErase: () => this.askErase(),
        })
      } else if (this.phase === Phase.Booting) {
        BootView({
          model: this.model,
          onStop: () => this.askStop(),
          onConsole: () => this.showConsole(),
        })
      } else if (this.phase === Phase.Running) {
        SideKeys({
          model: this.model,
          areaHeight: this.viewHeight,
          fullscreen: this.fullscreen,
          pcWindow: this.pcWindow,
          onToggleFullscreen: () => this.toggleFullscreen(),
          onSettings: () => {
            this.openSheet(SettingsDestination.Session);
          },
        })
        if (this.model.statsOn) {
          StatsPill({ model: this.model })
        }
        CameraNotice({ model: this.model })
        ProvisionBanner({ provisioner: this.model.provisioner })
      } else {
        EndView({
          model: this.model,
          onRestart: () => {
            this.model.restart();
          },
          onConsole: () => this.showConsole(),
          onHome: () => this.model.backHome(),
        })
      }

      if (this.panel !== SettingsDestination.None) {
        this.sheetOverlay()
      }

      if (this.locked) {
        this.passwordGate()
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor(Theme.background)
    .onAreaChange((oldValue: Area, newValue: Area) => {
      this.viewHeight = newValue.height as number;
      this.schedulePhoneAreaUpdate();
    })
    .bindContentCover($$this.consoleOpen, this.consoleSheetBuilder(), {
      modalTransition: ModalTransition.DEFAULT,
      onDisappear: () => {
        this.model.closeConsole();
        this.consoleOpen = false;
        this.updateSystemPointer();
      },
    })
  }

  @Builder
  passwordGate() {
    Column({ space: 14 }) {
      Image($r('app.media.ohdroid_icon'))
        .width(96)
        .height(96)
        .borderRadius(22)
      Text('Whdroid')
        .fontSize(30)
        .fontWeight(FontWeight.Bold)
        .fontColor(Theme.text)
      Text(this.hasAccessPassword ? '输入访问密码' : '首次使用，请设置访问密码')
        .fontSize(14)
        .fontColor(Theme.secondary)
      TextInput({
        placeholder: this.hasAccessPassword ? '访问密码' : '设置访问密码（4-8 位）',
        text: this.lockPassword,
      })
        .type(InputType.Password)
        .maxLength(8)
        .width('78%')
        .constraintSize({ maxWidth: 360 })
        .height(48)
        .fontColor(Theme.text)
        .backgroundColor(Theme.raised)
        .onChange((value: string) => {
          this.lockPassword = value;
          this.lockError = '';
        })
      if (!this.hasAccessPassword) {
        TextInput({ placeholder: '再次输入密码', text: this.lockConfirm })
          .type(InputType.Password)
          .maxLength(8)
          .width('78%')
          .constraintSize({ maxWidth: 360 })
          .height(48)
          .fontColor(Theme.text)
          .backgroundColor(Theme.raised)
          .onChange((value: string) => {
            this.lockConfirm = value;
            this.lockError = '';
          })
      }
      if (this.lockError.length > 0) {
        Text(this.lockError)
          .fontSize(13)
          .fontColor('#FF8A8A')
      }
      if (this.bootLogTail.length > 0) {
        Scroll() {
          Text(this.bootLogTail)
            .fontSize(10)
            .fontFamily('monospace')
            .fontColor(Theme.secondary)
            .textAlign(TextAlign.Start)
            .width('100%')
        }
        .width('90%')
        .constraintSize({ maxWidth: 360 })
        .height(180)
        .padding(10)
        .backgroundColor(Theme.raised)
        .borderRadius(12)
        .scrollBar(BarState.Auto)
      }
      Button(this.hasAccessPassword ? '进入' : '设置并进入')
        .width('78%')
        .constraintSize({ maxWidth: 360 })
        .height(46)
        .backgroundColor(Theme.accent)
        .fontColor(Theme.background)
        .onClick(() => {
          this.tryUnlock();
        })
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.Center)
    .backgroundColor(Theme.background)
    .padding({ left: 24, right: 24 })
  }

  private tryUnlock(): void {
    const password = this.lockPassword.trim();
    if (!this.hasAccessPassword) {
      if (password.length < 4) {
        this.lockError = '密码至少 4 位';
        return;
      }
      if (password !== this.lockConfirm.trim()) {
        this.lockError = '两次输入的密码不一致';
        return;
      }
      this.model.setAccessPassword(password);
      this.savedAccessPassword = password;
      this.hasAccessPassword = true;
    } else if (password !== this.savedAccessPassword) {
      this.lockError = '密码错误';
      this.lockPassword = '';
      return;
    }
    this.lockPassword = '';
    this.lockConfirm = '';
    this.lockError = '';
    this.locked = false;
  }

  @Builder
  sheetOverlay() {
    Stack({ alignContent: Alignment.Bottom }) {
      Column()
        .width('100%')
        .height('100%')
        .backgroundColor('#99000000')
        .onClick(() => this.closeSheet())
        .transition(TransitionEffect.OPACITY.animation({ duration: 180 }))

      Column() {
        this.sheetBuilder()
      }
      .width('100%')
      .height(this.panel === SettingsDestination.GuestFiles ? '94%' : '86%')
      .constraintSize({ maxWidth: 680, maxHeight: this.panelMaximumHeight() })
      .backgroundColor(Theme.background)
      .borderRadius({ topLeft: 24, topRight: 24 })
      .clip(true)
      .shadow({ radius: 24, color: '#99000000', offsetX: 0, offsetY: -6 })
      .transition(TransitionEffect.move(TransitionEdge.BOTTOM)
        .combine(TransitionEffect.OPACITY)
        .animation({ duration: 220, curve: Curve.EaseOut }))
    }
    .width('100%')
    .height('100%')
  }

  private panelMaximumHeight(): number | string {
    switch (this.panel) {
      case SettingsDestination.ProcessorMemory:
      case SettingsDestination.Storage:
        return 340;
      case SettingsDestination.InterfaceSize:
        return 570;
      case SettingsDestination.About:
        return 500;
      default:
        return '100%';
    }
  }

  @Builder
  sheetBuilder() {
    if (this.panel === SettingsDestination.About) {
      AboutSheet({
        model: this.model,
        onDone: () => this.closeSheet(),
      })
    } else if (this.panel === SettingsDestination.Snapshots) {
      SnapshotsSheet({
        model: this.model,
        onDone: () => this.closeSheet(),
      })
    } else if (this.panel === SettingsDestination.GuestFiles) {
      GuestFilesSheet({
        tools: this.model.guestTools,
        onBackToSettings: () => this.openSheet(SettingsDestination.Session),
        onDone: () => this.closeSheet(),
      })
    } else {
      SettingsSheet({
        model: this.model,
        panel: this.panel,
        onChanged: () => {
          this.settingsRevision += 1;
        },
        onDone: () => this.closeSheet(),
        onConsole: () => this.openConsoleFromSheet(),
        onGuestFiles: () => this.openSheet(SettingsDestination.GuestFiles),
        onStop: () => this.askStop(),
        onErase: () => this.askErase(),
        onAbout: () => this.openAboutFromSheet(),
      })
    }
  }

  @Builder
  consoleSheetBuilder() {
    ConsoleSheet({
      model: this.model,
      onDone: () => {
        this.consoleOpen = false;
        this.model.closeConsole();
      },
    })
  }

  private askStop(): void {
    AlertDialog.show({
      title: '停止 Android？',
      message: '停止会先让 Android 写回存储，然后结束会话。',
      autoCancel: true,
      primaryButton: {
        value: '取消',
        action: () => {},
      },
      secondaryButton: {
        value: '停止',
        fontColor: Theme.error,
        action: () => {
          this.closeSheet();
          this.model.stopGuest();
        },
      },
    });
  }

  private askErase(): void {
    const count = this.model.snapshots.length;
    const snapshots = count === 0 ? '' : count === 1 ? '和它的 1 个快照' : `和它的 ${count} 个快照`;
    AlertDialog.show({
      title: '擦除虚拟设备？',
      message: `将停止 Android 并删除系统盘、数据盘${snapshots}，下次启动重新初始化。此操作不可撤回。`,
      autoCancel: true,
      primaryButton: {
        value: '取消',
        action: () => {},
      },
      secondaryButton: {
        value: '擦除',
        fontColor: Theme.error,
        action: () => {
          this.closeSheet();
          this.model.eraseVirtualDevice();
        },
      },
    });
  }

  private showConsole(): void {
    this.model.openConsole();
    this.consoleOpen = true;
    this.updateSystemPointer();
  }

  private openSheet(panel: SettingsDestination): void {
    animateTo({ duration: 220, curve: Curve.EaseOut }, () => {
      this.panel = panel;
    });
    this.updateSystemPointer();
  }

  private closeSheet(): void {
    animateTo({ duration: 180, curve: Curve.EaseIn }, () => {
      this.panel = SettingsDestination.None;
    });
    this.updateSystemPointer();
  }

  private openConsoleFromSheet(): void {
    this.closeSheet();
    setTimeout(() => {
      this.showConsole();
    }, 260);
  }

  private openAboutFromSheet(): void {
    this.closeSheet();
    setTimeout(() => {
      this.openSheet(SettingsDestination.About);
    }, 300);
  }

  // The window shows the guest logical image, one image pixel per surface
  // pixel; map each axis through its own surface extent so a point lands
  // where the user sees it, including while the guest switches resolutions.
  private logicalPoint(xVp: number, yVp: number): number[] {
    const surfaceWidthVp = this.getUIContext().px2vp(this.surface.width);
    const surfaceHeightVp = this.getUIContext().px2vp(this.surface.height);
    const width = this.surface.width;
    const height = this.surface.height;
    if (surfaceWidthVp <= 0 || surfaceHeightVp <= 0 || width <= 0 || height <= 0) return [0, 0];
    const x = Math.round(xVp * width / surfaceWidthVp);
    const y = Math.round(yVp * height / surfaceHeightVp);
    return [Math.min(width - 1, Math.max(0, x)), Math.min(height - 1, Math.max(0, y))];
  }

  // The virtual touchscreen reports in the guest panel, the orientation the
  // display rotation turned the logical image into. Invert the turn the
  // presenter applied so the guest's own rotation lands on the tapped spot.
  private touchPoint(logical: number[]): number[] {
    if (this.model.guestWidth <= 0 || this.model.guestHeight <= 0) return [0, 0];
    const width = this.surface.width;
    const height = this.surface.height;
    let x = logical[0];
    let y = logical[1];
    switch (this.model.presentRotation() % 4) {
      case 1: {
        const turned = height - 1 - y;
        y = x;
        x = turned;
        break;
      }
      case 2:
        x = width - 1 - x;
        y = height - 1 - y;
        break;
      case 3: {
        const turned = width - 1 - x;
        x = y;
        y = turned;
        break;
      }
      default:
        break;
    }
    return [Math.min(this.model.guestWidth - 1, Math.max(0, x)),
      Math.min(this.model.guestHeight - 1, Math.max(0, y))];
  }

  // The running guest renders Android's pointer in the surface; the window
  // cursor is hidden only while the system pointer is over that surface. Host
  // overlays (side keys, settings, console) and leaving the page restore it.
  private systemPointerShouldHide(): boolean {
    return this.phase === Phase.Running && this.pageVisible && this.pointerOverDesktop &&
      this.panel === SettingsDestination.None && !this.consoleOpen;
  }

  private updateSystemPointer(): void {
    const hide = this.systemPointerShouldHide();
    if (this.systemPointerInitialized && hide === this.systemPointerHidden) return;
    try {
      pointer.setPointerVisibleSync(!hide);
      this.systemPointerHidden = hide;
      this.systemPointerInitialized = true;
      hilog.info(0x0000, 'Ohdroid', 'system-pointer %{public}s over-guest=%{public}d running=%{public}d',
        hide ? 'HIDE' : 'SHOW', this.pointerOverDesktop ? 1 : 0, this.phase === Phase.Running ? 1 : 0);
    } catch (err) {
      hilog.warn(0x0000, 'Ohdroid', 'Cannot set system pointer: %{public}s', JSON.stringify(err));
    }
  }

  private handleTouch(event: TouchEvent): void {
    if (this.model.phase !== Phase.Running) return;
    if (event.source !== SourceType.TouchScreen) return;
    if (event.changedTouches.length === 0) return;
    const touch = event.changedTouches[0];
    if (event.type === TouchType.Down) {
      this.model.sideKeysOpen = false;
      const point = this.touchPoint(this.logicalPoint(touch.x, touch.y));
      this.model.touchGuest(point[0], point[1], TouchKind.Down);
    } else if (event.type === TouchType.Move) {
      const point = this.touchPoint(this.logicalPoint(touch.x, touch.y));
      this.model.touchGuest(point[0], point[1], TouchKind.Move);
    } else if (event.type === TouchType.Up || event.type === TouchType.Cancel) {
      this.model.touchGuest(0, 0, TouchKind.Up);
    }
  }

  // The pointer enters the picture: the guest cursor is warped onto it once,
  // and the anchor here matches, so the following motion is forwarded as the
  // host pointer's displacement.
  private enterGuest(xVp: number, yVp: number): void {
    if (this.model.phase !== Phase.Running) return;
    const point = this.logicalPoint(xVp, yVp);
    this.model.warpPointerTo(point[0], point[1]);
    this.pointerSet = true;
    this.pointerX = xVp;
    this.pointerY = yVp;
  }

  // Forward the host pointer's displacement. The model divides it by the
  // guest's rest gain, the lowest point of the guest's acceleration curve:
  // the cursor never falls behind, so it reaches the display edges before
  // the host pointer runs out of room.
  private handleMouse(event: MouseEvent): void {
    if (this.model.phase !== Phase.Running) return;
    if (event.action === MouseAction.Move || event.action === MouseAction.Press ||
      event.action === MouseAction.Release) {
      const surfaceWidthVp = this.getUIContext().px2vp(this.surface.width);
      const surfaceHeightVp = this.getUIContext().px2vp(this.surface.height);
      if (!this.pointerSet) {
        this.pointerSet = true;
        this.pointerX = event.x;
        this.pointerY = event.y;
      } else if (surfaceWidthVp > 0 && surfaceHeightVp > 0 &&
        this.surface.width > 0 && this.surface.height > 0) {
        const dx = Math.round((event.x - this.pointerX) * this.surface.width / surfaceWidthVp);
        const dy = Math.round((event.y - this.pointerY) * this.surface.height / surfaceHeightVp);
        this.model.movePointer(dx, dy);
        this.pointerX = event.x;
        this.pointerY = event.y;
      }
    }
    if (event.action !== MouseAction.Press && event.action !== MouseAction.Release) return;
    let button = -1;
    if (event.button === MouseButton.Left) button = 0;
    if (event.button === MouseButton.Right) button = 1;
    if (event.button === MouseButton.Middle) button = 2;
    if (button >= 0) {
      this.model.mouseButton(button, event.action === MouseAction.Press);
    }
  }
}

@Component
struct CameraNotice {
  @ObjectLink model: SessionModel;

  build() {
    if (this.model.cameraNotice.length > 0) {
      Column() {
        Column() {
          NoticeCard({
            title: 'Android 相机',
            text: this.model.cameraNotice,
            showClose: true,
            onClose: () => this.model.dismissCameraNotice(),
          })
        }
        .width('86%')
        .constraintSize({ maxWidth: 500 })
      }
      .width('100%')
      .margin({ top: this.model.statsOn ? 58 : 16 })
      .hitTestBehavior(HitTestMode.Transparent)
    }
  }
}

// Provisioning runs in the background once Android has booted. This pill is
// the only place its progress is visible; it never takes touches away from
// the guest.
@Component
struct ProvisionBanner {
  @ObjectLink provisioner: GuestProvisioner;

  build() {
    Stack({ alignContent: Alignment.Bottom }) {
      if (this.provisioner.working || this.provisioner.failed || this.provisioner.installed) {
        Text(this.provisioner.status.length > 0 ? this.provisioner.status : '正在准备预置应用…')
          .fontSize(14)
          .fontColor('#FFFFFF')
          .padding({ left: 16, right: 16, top: 10, bottom: 10 })
          .backgroundColor('#D9222222')
          .borderRadius(20)
          .margin({ bottom: 108 })
      }
    }
    .width('100%')
    .height('100%')
    .hitTestBehavior(HitTestMode.None)
  }
}
