import { common } from '@kit.AbilityKit';
import { util } from '@kit.ArkTS';
import { fileIo as fs } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import hongyun from 'libhongyun_terminal.so';

const SYSTEM: string = 'hongyun-system.img';
const RAMDISK: string = 'hongyun-initramfs.cpio.gz';
const STATE: string = 'hongyun-state-seed.img.gz';
const MAX_CONSOLE: number = 65536;
const BOOT_LOG: string = 'HongyunBoot';
const GUEST_LOG: string = 'HongyunGuest';
const GUEST_LOG_CHARS: number = 768;

enum GuestInput { Key, Motion, Wheel, Button, ReleaseAll }

interface GuestMedia {
  systemSha256: string;
  systemBytes?: number;
  reuseInstalledSystem?: boolean;
  stateBytes: number;
  guestArgs: string[];
}

@Entry
@Component
struct Index {
  @State private status: string = '等待启动';
  @State private console: string = '';
  @State private command: string = '';
  @State private active: boolean = false;
  @State private starting: boolean = false;
  @State private stopping: boolean = false;
  @State private desktop: boolean = false;
  private visible: boolean = false;
  private timer: number = -1;
  private surface: XComponentController = new XComponentController();
  private scroll: Scroller = new Scroller();
  private decoder: util.TextDecoder = util.TextDecoder.create('utf-8');
  private surfaceWidth: number = 800;
  private surfaceHeight: number = 500;
  private repaint: boolean = true;
  private lastX: number = -1;
  private lastY: number = -1;
  private guestLogging: boolean = false;
  private pendingGuestLog: string = '';

  aboutToAppear(): void {
    this.visible = true;
    this.guestLogging = AppStorage.get<boolean>('hongyunGuestLogging') ?? false;
    this.active = hongyun.running();
    if (this.active) this.status = '运行中';
    this.timer = setInterval(() => this.poll(), 33);
  }

  aboutToDisappear(): void {
    this.visible = false;
    this.flushGuestLog();
    this.releaseKeys();
    clearInterval(this.timer);
    this.timer = -1;
    if (this.active && !this.stopping) hongyun.stopGuest();
  }

  private async start(): Promise<void> {
    this.starting = true;
    this.console = '';
    this.decoder = util.TextDecoder.create('utf-8');
    this.pendingGuestLog = '';
    hilog.info(0, BOOT_LOG, 'Starting guest');
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const resources = ctx.resourceManager;
      const media = JSON.parse(util.TextDecoder.create('utf-8').decodeToString(
        resources.getRawFileContentSync('hongyun-media.json'))) as GuestMedia;
      if (!/^[0-9a-f]{64}$/.test(media.systemSha256) ||
        !Number.isSafeInteger(media.stateBytes) || media.stateBytes <= 0) {
        throw new Error('介质清单无效');
      }
      const path = `${ctx.filesDir}/hongyun-system-${media.systemSha256}.img`;
      this.status = '准备系统盘';
      if (media.reuseInstalledSystem) {
        const size = media.systemBytes ?? 0;
        if (!Number.isSafeInteger(size) || size <= 0 || !fs.accessSync(path)) {
          throw new Error('找不到已准备的系统盘，请使用含系统盘的安装包。');
        }
        const disk = fs.statSync(path);
        if (!disk.isFile() || disk.size !== size) {
          throw new Error('已准备的系统盘大小不匹配，请使用含系统盘的安装包。');
        }
        hilog.info(0, BOOT_LOG, 'Reusing the installed system disk');
      } else {
        const system = resources.getRawFdSync(SYSTEM);
        try {
          const error = await hongyun.provisionSystem(path, system.fd, system.offset, system.length);
          if (error !== 0) throw new Error(`系统盘准备失败 (${error})`);
        } finally {
          resources.closeRawFdSync(SYSTEM);
        }
      }
      hilog.info(0, BOOT_LOG, 'System disk ready');
      if (!this.visible) return;

      const ramdisk = resources.getRawFdSync(RAMDISK);
      try {
        const seed = resources.getRawFdSync(STATE);
        try {
          const result = hongyun.start(ctx.cacheDir, ctx.filesDir, path, media.stateBytes,
            ramdisk.fd, ramdisk.offset, ramdisk.length, seed.fd, seed.offset, seed.length, media.guestArgs);
          if (result < 0) throw new Error(`客体启动失败 (${result})`);
          hilog.info(0, BOOT_LOG, 'Guest worker started tid=%{public}d', result);
        } finally {
          resources.closeRawFdSync(STATE);
        }
      } finally {
        resources.closeRawFdSync(RAMDISK);
      }
      this.active = true;
      this.repaint = true;
      this.status = '运行中';
    } catch (error) {
      this.status = '无法启动 OpenHarmony';
      this.console = (error as Error).message || '请确认构建时已装配客体介质和运行库。';
      hilog.error(0, BOOT_LOG, 'Guest startup failed: %{public}s', this.console);
    } finally {
      this.starting = false;
    }
  }

  private stop(): void {
    const error = hongyun.stopGuest();
    if (error === 0) {
      hilog.info(0, BOOT_LOG, 'Guest shutdown requested');
      this.stopping = true;
      this.status = '正在关机';
    } else {
      hilog.error(0, BOOT_LOG, 'Guest shutdown request failed: %{public}d', error);
      this.status = `关机请求失败 (${error})`;
    }
  }

  private logGuest(text: string): void {
    if (!this.guestLogging) return;
    this.pendingGuestLog += text.replace(/\r/g, '');
    while (this.pendingGuestLog.length >= GUEST_LOG_CHARS) {
      const lastLine = this.pendingGuestLog.lastIndexOf('\n', GUEST_LOG_CHARS - 1);
      const lastUnit = this.pendingGuestLog.charCodeAt(GUEST_LOG_CHARS - 1);
      const maxChars = lastUnit >= 0xd800 && lastUnit <= 0xdbff ? GUEST_LOG_CHARS - 1 : GUEST_LOG_CHARS;
      this.flushGuestLog(lastLine >= 0 ? lastLine + 1 : maxChars);
    }
    const lastLine = this.pendingGuestLog.lastIndexOf('\n');
    if (lastLine >= 0) this.flushGuestLog(lastLine + 1);
  }

  private flushGuestLog(count: number = this.pendingGuestLog.length): void {
    if (count === 0) return;
    hilog.info(0, GUEST_LOG, '%{public}s', this.pendingGuestLog.slice(0, count));
    this.pendingGuestLog = this.pendingGuestLog.slice(count);
  }

  private poll(): void {
    if (!this.active) return;
    const result = hongyun.read();
    if (result.bytes.byteLength > 0) {
      const text = this.decoder.decodeToString(new Uint8Array(result.bytes), { stream: true });
      this.logGuest(text);
      this.console = (this.console + text).slice(-MAX_CONSOLE);
      if (!this.desktop) this.scroll.scrollEdge(Edge.Bottom);
    }
    if (result.stopError !== 0) {
      hilog.error(0, BOOT_LOG, 'Guest shutdown failed: %{public}d', result.stopError);
      this.stopping = false;
      this.status = `关机请求失败 (${result.stopError})`;
    }
    if (result.exited) {
      this.flushGuestLog();
      hilog.info(0, BOOT_LOG, 'Guest exited errno=%{public}d', result.error);
      this.active = false;
      this.stopping = false;
      this.desktop = false;
      this.status = result.error === 0 ? '客体已退出' : `客体退出 (${result.error})`;
      return;
    }
    if (this.desktop) {
      const id = this.surface.getXComponentSurfaceId();
      if (id.length > 0) {
        const result = hongyun.present(BigInt(id), this.surfaceWidth, this.surfaceHeight, 0, this.repaint);
        if (result === 0 && this.repaint) {
          this.repaint = false;
          hilog.info(0, BOOT_LOG, 'Presented guest frame on desktop surface');
        }
      }
    }
  }

  private sendConsole(): void {
    if (!this.active || this.command.length === 0) return;
    const bytes = new Uint8Array(util.TextEncoder.create().encodeInto(this.command + '\n'));
    if (hongyun.write(bytes.buffer) >= 0) this.command = '';
  }

  private releaseKeys(): void {
    this.lastX = -1;
    this.lastY = -1;
    if (this.active) hongyun.input(GuestInput.ReleaseAll, 0, 0);
  }

  private mouse(event: MouseEvent): void {
    if (!this.active) return;
    if (this.lastX >= 0 && this.lastY >= 0) {
      const x = Math.round(event.x - this.lastX);
      const y = Math.round(event.y - this.lastY);
      if (x !== 0 || y !== 0) hongyun.input(GuestInput.Motion, x, y);
    }
    this.lastX = event.x;
    this.lastY = event.y;
    if (event.action !== MouseAction.Press && event.action !== MouseAction.Release) return;
    const button = event.button === MouseButton.Left ? 0 : event.button === MouseButton.Right ? 1 :
      event.button === MouseButton.Middle ? 2 : -1;
    if (button >= 0) hongyun.input(GuestInput.Button, button, event.action === MouseAction.Press ? 1 : 0);
  }

  build() {
    Column({ space: 16 }) {
      Row({ space: 12 }) {
        Column({ space: 4 }) {
          Text($r('app.string.app_name')).fontSize(24).fontWeight(FontWeight.Bold).fontColor('#F7F6F2')
          Text(this.status).fontSize(14).fontColor('#BAC4C7')
        }.alignItems(HorizontalAlign.Start).layoutWeight(1)
        Button(this.desktop ? '控制台' : '桌面')
          .enabled(this.active)
          .backgroundColor('#343E42')
          .onClick(() => {
            this.releaseKeys();
            this.desktop = !this.desktop;
            this.repaint = true;
          })
        Button(this.active ? '关机' : '启动 OpenHarmony')
          .enabled(!this.starting && !this.stopping)
          .backgroundColor('#9F3E30')
          .onClick(() => {
            if (this.active) this.stop();
            else this.start();
          })
      }.width('100%')

      if (this.desktop) {
        XComponent({ type: XComponentType.SURFACE, controller: this.surface })
          .width('100%').layoutWeight(1).backgroundColor(Color.Black)
          .focusable(true).focusOnTouch(true)
          .onBlur(() => this.releaseKeys())
          .onHover((hovering: boolean) => {
            if (!hovering) this.releaseKeys();
          })
          .onAreaChange((_old: Area, area: Area) => {
            const ui = this.getUIContext();
            this.surfaceWidth = Math.max(1, Math.round(ui.vp2px(Number(area.width))));
            this.surfaceHeight = Math.max(1, Math.round(ui.vp2px(Number(area.height))));
            this.repaint = true;
          })
          .onMouse((event: MouseEvent) => this.mouse(event))
          .onAxisEvent((event: AxisEvent) => {
            if (event.action === AxisAction.BEGIN || event.action === AxisAction.UPDATE) {
              hongyun.input(GuestInput.Wheel, Math.sign(event.getHorizontalAxisValue()),
                -Math.sign(event.getVerticalAxisValue()));
            }
          })
          .onKeyEvent((event: KeyEvent) => {
            if (hongyun.input(GuestInput.Key, event.keyCode, event.type === KeyType.Down ? 1 : 0) === 0) {
              event.stopPropagation();
              return true;
            }
            return false;
          })
      } else {
        Scroll(this.scroll) {
          Text(this.console.length > 0 ? this.console : '启动后将在这里显示客体日志。')
            .width('100%').fontFamily('monospace').fontSize(13).fontColor('#E3E8E8').padding(16)
        }.width('100%').layoutWeight(1).backgroundColor('#1A2226').borderRadius(8)
        Row({ space: 12 }) {
          TextInput({ placeholder: '发送到客体控制台', text: this.command })
            .layoutWeight(1).fontColor('#F7F6F2').backgroundColor('#1A2226')
            .enabled(this.active)
            .onChange((value: string) => { this.command = value; })
            .onSubmit(() => this.sendConsole())
          Button('发送').enabled(this.active && this.command.length > 0)
            .backgroundColor('#343E42').onClick(() => this.sendConsole())
        }.width('100%')
      }
    }.width('100%').height('100%').padding(20).backgroundColor('#111518')
  }
}
