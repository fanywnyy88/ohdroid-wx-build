import { promptAction } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { SessionController, SessionPhase, WineProcess } from '../service/SessionController';

// Background poll interval. The list refreshes silently: no spinner or
// disabled button marks each poll, and an unchanged process set is not
// reassigned, so the rows stay visually stable.
const REFRESH_INTERVAL_MS: number = 2000;
const REPLY_TIMEOUT_MS: number = 15000;

@Component
export struct RunningView {
  @Consume @Watch('onSessionEvent') session: SessionController;
  @Consume desktopActive: boolean;
  @State rows: WineProcess[] = [];
  @State ending: boolean = false;
  @State failed: boolean = false;
  private pending: number = -1;
  private startedAt: number = 0;
  private cursor: number = 0;
  private collected: WineProcess[] = [];
  private signature: string = '';
  // A single transient failure must not flip the empty state to an error and
  // back on the next successful poll; require two consecutive failures.
  private failures: number = 0;
  private timer: number = -1;

  aboutToAppear(): void {
    this.refresh();
    this.timer = setInterval(() => { this.refresh(); }, REFRESH_INTERVAL_MS);
  }

  aboutToDisappear(): void {
    clearInterval(this.timer);
    this.pending = -1;
  }

  private noteFailure(): void {
    this.failures += 1;
    if (this.failures >= 2) this.failed = true;
  }

  private noteSuccess(): void {
    this.failures = 0;
    this.failed = false;
  }

  private sendPage(cursor: number): void {
    this.pending = this.session.listWineProcesses(cursor);
    hilog.info(0, 'WineTong', 'Process list cursor=%{public}d id=%{public}d', cursor, this.pending);
    this.startedAt = Date.now();
    this.cursor = cursor;
    if (this.pending < 0) this.noteFailure();
  }

  private refresh(): void {
    if (this.session.phase !== SessionPhase.Desktop) return;
    // The launcher stays mounted behind the desktop view; polling there would
    // spend guest time on a list nobody sees.
    if (this.desktopActive) return;
    if (this.pending >= 0 && Date.now() - this.startedAt < REPLY_TIMEOUT_MS) return;
    if (this.ending) {
      this.ending = false;
      promptAction.showToast({ message: $r('app.string.running_end_failed') });
    }
    this.collected = [];
    this.sendPage(0);
  }

  private onSessionEvent(): void {
    if (this.session.phase !== SessionPhase.Desktop) {
      this.rows = [];
      this.signature = '';
      this.pending = -1;
      this.ending = false;
      this.failures = 0;
      this.failed = false;
      return;
    }
    const reply = this.session.processReply;
    if (reply === null || reply.requestId !== this.pending) return;
    this.pending = -1;
    if (this.ending) {
      this.ending = false;
      promptAction.showToast({ message: reply.ok ? $r('app.string.running_end_done') :
        $r('app.string.running_end_failed') });
      this.refresh();
      return;
    }
    if (!reply.ok || (reply.nextCursor !== 0 && reply.nextCursor <= this.cursor)) {
      this.noteFailure();
      return;
    }
    this.noteSuccess();
    this.collected = this.collected.concat(reply.processes);
    if (reply.nextCursor !== 0) {
      this.sendPage(reply.nextCursor);
      return;
    }
    const next = this.collected.sort((a: WineProcess, b: WineProcess): number =>
      Number(a.protectedProcess) - Number(b.protectedProcess) || a.name.localeCompare(b.name) || a.pid - b.pid);
    // Reassign only when the process set changed; a periodic poll returning
    // the same rows must not rebuild the list.
    const signature = next.map((process: WineProcess): string => process.pid + '|' +
      process.createdHigh + '|' + process.createdLow + '|' + process.name + '|' +
      String(process.protectedProcess)).join(',');
    if (signature !== this.signature) {
      this.signature = signature;
      this.rows = next;
    }
  }

  private confirmEnd(process: WineProcess): void {
    if (this.ending || process.protectedProcess) return;
    AlertDialog.show({
      title: $r('app.string.running_end_title', process.name),
      message: $r('app.string.running_end_message'),
      primaryButton: { value: $r('app.string.dialog_cancel'), action: () => {} },
      secondaryButton: { value: $r('app.string.running_end'), action: () => { this.end(process); } }
    });
  }

  private end(process: WineProcess): void {
    if (this.ending || this.session.phase !== SessionPhase.Desktop) return;
    const request = this.session.endWineProcess(process);
    if (request < 0) {
      promptAction.showToast({ message: $r('app.string.running_end_failed') });
      return;
    }
    this.pending = request;
    this.startedAt = Date.now();
    this.ending = true;
  }

  @Builder
  emptyState() {
    Column({ space: 10 }) {
      SymbolGlyph($r('sys.symbol.list_bullet'))
        .fontSize(44)
        .fontColor([$r('app.color.text_secondary')])
      Text(this.failed ? $r('app.string.running_refresh_failed') : $r('app.string.running_empty_title'))
        .fontSize(16)
        .fontColor($r('app.color.text_primary'))
    }
    .width('100%')
    .layoutWeight(1)
    .justifyContent(FlexAlign.Center)
    .padding(24)
  }

  @Builder
  processRow(process: WineProcess) {
    Row({ space: 10 }) {
      Column({ space: 3 }) {
        Text(process.name)
          .fontSize(15)
          .fontColor($r('app.color.text_primary'))
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
        Text($r('app.string.running_pid', process.pid))
          .fontSize(11)
          .fontColor($r('app.color.text_secondary'))
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)
      if (process.protectedProcess) {
        Text($r('app.string.running_protected'))
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
      } else {
        Button($r('app.string.running_end'), { type: ButtonType.Normal })
          .fontSize(13)
          .height(36)
          .fontColor($r('app.color.danger'))
          .backgroundColor($r('app.color.control_background'))
          .enabled(!this.ending)
          .onClick(() => { this.confirmEnd(process); })
      }
    }
    .width('100%')
    .height(58)
    .padding({ left: 14, right: 14 })
    .borderRadius(8)
    .backgroundColor($r('app.color.card_background'))
  }

  build() {
    Column({ space: 8 }) {
      if (this.rows.length === 0) {
        this.emptyState()
      } else {
        if (this.failed) {
          Text($r('app.string.running_refresh_failed')).fontColor($r('app.color.danger')).fontSize(13)
        }
        List({ space: 6 }) {
          ForEach(this.rows, (process: WineProcess) => {
            ListItem() {
              this.processRow(process)
            }
          }, (process: WineProcess): string => process.pid + '|' + process.createdHigh + '|' +
            process.createdLow + '|' + process.name + '|' + String(process.protectedProcess))
        }
        .width('100%')
        .layoutWeight(1)
      }
    }
    .width('100%')
    .height('100%')
    .padding({ left: 16, right: 16, top: 18, bottom: 14 })
    .alignItems(HorizontalAlign.Start)
  }
}
