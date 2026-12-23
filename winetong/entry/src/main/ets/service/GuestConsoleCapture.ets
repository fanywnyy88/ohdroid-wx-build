// Guest console capture for WineTong: the rolling 48-char report window the
// session's output scan folds every chunk into, the bounded guest log tail
// behind the settings page's log export, the post-READY log-forward slice
// and the guest-side text-protocol markers (the WINETONG_* console markers
// and the `wine --version` report pattern).
//
// The module imports nothing on purpose: tests/guest-console-capture-test.mjs
// transpiles this exact source on the build host and asserts on it, so the
// shipped tail/marker logic and the checked logic cannot drift. The stateful
// half (the window and the log buffer) is owned by SessionController through
// a single GuestConsoleCapture instance; the marker-to-phase decisions stay
// in the controller's update() (they are session lifecycle, not capture).
// SessionController delegates here for the capture mechanics only — the
// hilog forwarding gate reads the session phase, which lives there.

// Fold window carried between console chunks: a marker split by the worker's
// write boundary is still detected on the next tick because its head rides
// in this window (every guest marker is shorter than the window).
const CONSOLE_TAIL_CHARS: number = 48;

// Guest console forwarding cap per chunk (chars): a boot-time burst line is
// forwarded truncated rather than flooding hilog. See forwardSlice.
const FORWARD_LOG_MAX_CHARS: number = 2048;

// Guest console tail kept for the settings page's log export. Chars, not
// bytes — a bounded upper bound is what the export needs, and the cap only
// ever trims the oldest chunks.
const GUEST_LOG_MAX_CHARS: number = 256 * 1024;

// Guest-side console markers of the session protocol (one per line in
// practice; matching is plain substring on the folded report, so a marker
// only ever matches with this exact spelling — case included).
export const MARKER_READY: string = 'WINETONG_READY';
export const MARKER_LINUX_READY: string = 'WINETONG_LINUX_READY';
export const MARKER_WESTON_READY: string = 'WINETONG_WESTON_READY';
export const MARKER_DESKTOP_STARTING: string = 'WINETONG_DESKTOP_STARTING';
export const MARKER_SESSION_ENDED: string = 'WINETONG_SESSION_ENDED';
export const MARKER_HOSTFS_MOUNT_FAILED: string = 'WINETONG_HOSTFS_MOUNT_FAILED';
export const MARKER_HOSTFS_IO_COMPLETE: string = 'WINETONG_HOSTFS_WINE_IO_COMPLETE';
export const MARKER_PE32PLUS_PE32_IO_OK: string = 'WINETONG_PE32PLUS_PE32_IO_OK';

// The guest session prints `wine --version` (e.g. "wine-10.0 (Ubuntu
// 10.0~repack-12ubuntu1)") before initializing the prefix. The first match
// of this pattern in the console scan window is the About page's Wine /
// Ubuntu packaging report; the version token has a digit right after the
// dash, which no other console line produces.
const WINE_REPORT_PATTERN: RegExp = /wine-[0-9][0-9A-Za-z.~_-]*( \([^)\n]{0,80}\))?/;

// The prefix of the guest console chunk forwarded to hilog (truncated beyond
// the cap). Pure.
export function forwardSlice(text: string): string {
  return text.slice(0, FORWARD_LOG_MAX_CHARS);
}

// First `wine --version`-shaped token in the folded report, '' when the
// report carries none yet. The caller treats '' as "keep scanning". Pure.
export function matchWineReport(report: string): string {
  const found = report.match(WINE_REPORT_PATTERN);
  return found !== null && found.length > 0 && found[0] !== undefined ? found[0] : '';
}

// Stateful capture core: the report fold window plus the bounded guest log
// tail. One instance per SessionController; every method maps one statement
// of the controller's former update()/startIfNeeded() console handling, in
// the same call order.
export class GuestConsoleCapture {
  private reportTail: string = '';
  // Bounded guest console tail for the settings page's log export (see
  // appendGuestLog). Survives retries on purpose — a failed attempt is
  // exactly the content a diagnostic export needs — and resets with the
  // process.
  private guestLogChunks: string[] = [];
  private guestLogChars: number = 0;

  // Drops the folded-report window of the previous attempt: a failure marker
  // left in it (WINETONG_SESSION_ENDED, WINETONG_HOSTFS_MOUNT_FAILED) would
  // match on the first update() of the new attempt and re-fail the retry
  // instantly. The guest log tail is intentionally NOT dropped (see
  // guestLogChunks above).
  resetTail(): void {
    this.reportTail = '';
  }

  // The folded report of this tick: the carried window plus the fresh chunk.
  // Detection runs on the whole fold; pure read, no state moves yet.
  combineReport(text: string): string {
    return this.reportTail + text;
  }

  // Carries the last CONSOLE_TAIL_CHARS of the folded report into the next
  // tick. The caller runs this after the marker scan of the same tick, at
  // the position of the statement it replaces.
  advanceTail(report: string): void {
    this.reportTail = report.slice(-CONSOLE_TAIL_CHARS);
  }

  // Bounded guest console tail for the settings page's log export. Chunks
  // accumulate until the cap, then the oldest chunks drop from the front.
  appendGuestLog(text: string): void {
    this.guestLogChunks.push(text);
    this.guestLogChars += text.length;
    while (this.guestLogChars > GUEST_LOG_MAX_CHARS && this.guestLogChunks.length > 1) {
      const dropped = this.guestLogChunks.shift();
      if (dropped !== undefined) {
        this.guestLogChars -= dropped.length;
      }
    }
  }

  // The retained console tail (oldest first). Consumed by the log export
  // only — never rendered in the UI.
  guestLogText(): string {
    return this.guestLogChunks.join('');
  }
}
