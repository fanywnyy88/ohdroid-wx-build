// About page for WineTong: app / Wine versions, the display stack, the C/Z
// host filesystem space and the guest disk capacity, and the open-source
// notice. The app version comes from the bundle and the Wine version from the
// guest console's `wine --version` report captured by the session controller.
// Guest-internal free space has no channel in M1 (the ctl protocol carries
// no space query), so the guest row shows the disk's total capacity.
import { common } from '@kit.AbilityKit';
import { statfs } from '@kit.CoreFileKit';
import { AppIdentity, appIdentity, guestDiskTotalBytes } from '../service/SystemInfo';
import { listDir } from '../service/FileModel';
import { SessionController, SessionPhase } from '../service/SessionController';
import { fmtSize } from './FilesView';

// Wine version and packager suffix parsed from the guest report
// ("wine-10.0 (Ubuntu 10.0~repack-12ubuntu1)" -> 10.0 + Ubuntu
// 10.0~repack-12ubuntu1). A report without a closing parenthetical keeps its
// version and carries no packager. Null when the report is not a wine
// version line. Pure.
export interface WineReportParts {
  version: string;
  packager: string;
}

export function wineReportParts(report: string): WineReportParts | null {
  const trimmed: string = report.trim();
  if (!trimmed.startsWith('wine-')) {
    return null;
  }
  let body: string = trimmed.substring(5);
  let packager: string = '';
  const paren: number = body.indexOf(' (');
  if (paren >= 0 && body.endsWith(')')) {
    packager = body.substring(paren + 2, body.length - 1);
    body = body.substring(0, paren);
  }
  const parts: WineReportParts = { version: body, packager: packager };
  return parts;
}

@Component
export struct AboutView {
  // Phase moves re-probe the Z grant row; the wine report is read live off
  // the controller (first-tier assignments drive the watcher).
  @Consume @Watch('onSessionEvent') session: SessionController;
  @State private phase: SessionPhase = SessionPhase.Starting;
  @State private identity: AppIdentity = { bundleName: '', versionName: '', engine: '' };
  // Host filesystem space in bytes; -1 = unknown (renders a dash). Z space
  // only counts when the grant channel is usable (the same signal the files
  // page uses); a failing statvfs through a granted channel also renders a
  // dash rather than an error.
  @State private cFree: number = -1;
  @State private cTotal: number = -1;
  @State private zUsable: boolean = false;
  @State private zFree: number = -1;
  @State private zTotal: number = -1;
  // Guest disk total capacity in bytes; -1 before the image is prepared.
  @State private guestTotal: number = -1;

  aboutToAppear(): void {
    this.phase = this.session.phase;
    const context = this.hostContext();
    this.identity = appIdentity(context);
    this.guestTotal = guestDiskTotalBytes(context);
    this.refreshSpace();
  }

  private hostContext(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  private refreshSpace(): void {
    const context = this.hostContext();
    try {
      this.cFree = statfs.getFreeSizeSync(this.session.driveCRoot(context));
      this.cTotal = statfs.getTotalSizeSync(this.session.driveCRoot(context));
    } catch (_) {
      this.cFree = -1;
      this.cTotal = -1;
    }
    this.zUsable = listDir(this.session.driveZRoot(), '') !== null;
    this.zFree = -1;
    this.zTotal = -1;
    if (this.zUsable) {
      try {
        this.zFree = statfs.getFreeSizeSync(this.session.driveZRoot());
        this.zTotal = statfs.getTotalSizeSync(this.session.driveZRoot());
      } catch (_) {
        this.zFree = -1;
        this.zTotal = -1;
      }
    }
  }

  private onSessionEvent(): void {
    // The watcher fires on every console tick; the phase comparison bounds
    // the re-probe to actual phase moves (the download grant settles during
    // boot).
    if (this.session.phase !== this.phase) {
      this.phase = this.session.phase;
      this.refreshSpace();
    }
  }

  private wineVersion(): string {
    const parts = wineReportParts(this.session.guestWineReport);
    return parts !== null ? parts.version : '';
  }

  @Builder
  infoRow(label: Resource, value: Resource | string) {
    Row({ space: 10 }) {
      Text(label)
        .fontSize(14)
        .fontColor($r('app.color.text_secondary'))
        .layoutWeight(1)
      Text(value)
        .fontSize(14)
        .fontColor($r('app.color.text_primary'))
        .maxLines(1)
        .textOverflow({ overflow: TextOverflow.Ellipsis })
    }
    .width('100%')
    .alignItems(VerticalAlign.Center)
  }

  @Builder
  versionCard() {
    Column({ space: 12 }) {
      Text($r('app.string.about_section_version'))
        .fontSize(16)
        .fontColor($r('app.color.text_primary'))
        .width('100%')
      this.infoRow($r('app.string.about_app_version'),
        this.identity.versionName.length > 0 ? this.identity.versionName :
          $r('app.string.about_value_none'))
      this.infoRow($r('app.string.about_wine'),
        this.wineVersion().length > 0 ? this.wineVersion() : $r('app.string.about_value_none'))
      this.infoRow($r('app.string.about_display_stack'),
        $r('app.string.about_display_stack_value'))
    }
    .width('100%')
    .padding(14)
    .borderRadius(10)
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  environmentCard() {
    Column({ space: 12 }) {
      Text($r('app.string.about_section_environment'))
        .fontSize(16)
        .fontColor($r('app.color.text_primary'))
        .width('100%')
      Text($r('app.string.about_section_space'))
        .fontSize(14)
        .fontColor($r('app.color.text_primary'))
        .width('100%')
        .margin({ top: 4 })
      this.infoRow($r('app.string.about_space_c'),
        this.cFree >= 0 && this.cTotal >= 0 ?
          $r('app.string.about_space_value', fmtSize(this.cFree), fmtSize(this.cTotal)) :
          $r('app.string.about_value_none'))
      this.infoRow($r('app.string.about_space_z'),
        this.zUsable && this.zFree >= 0 && this.zTotal >= 0 ?
          $r('app.string.about_space_value', fmtSize(this.zFree), fmtSize(this.zTotal)) :
          $r('app.string.about_value_none'))
      this.infoRow($r('app.string.about_space_guest'),
        this.guestTotal >= 0 ? $r('app.string.about_space_total', fmtSize(this.guestTotal)) :
          $r('app.string.about_value_none'))
    }
    .width('100%')
    .padding(14)
    .borderRadius(10)
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  openSourceCard() {
    Column({ space: 10 }) {
      Text($r('app.string.about_open_source'))
        .fontSize(16)
        .fontColor($r('app.color.text_primary'))
        .width('100%')
      Text($r('app.string.about_open_source_body'))
        .fontSize(12)
        .fontColor($r('app.color.text_secondary'))
        .width('100%')
    }
    .width('100%')
    .padding(14)
    .borderRadius(10)
    .backgroundColor($r('app.color.card_background'))
    .alignItems(HorizontalAlign.Start)
  }

  build() {
    Scroll() {
      Column({ space: 12 }) {
        this.versionCard()
        this.environmentCard()
        this.openSourceCard()
      }
      .width('100%')
      .padding(12)
    }
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Off)
    .align(Alignment.Top)
  }
}
