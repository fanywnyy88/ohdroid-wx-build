// File browser for WineTong’s Windows drive and shared downloads. Imports target the open directory.
import { common } from '@kit.AbilityKit';
import { LengthMetrics, promptAction } from '@kit.ArkUI';
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { FileEntry, FileTransfer, createDriveDirectory, pasteDriveEntry, listDir, importFromPicker,
  importFolderFromPicker, exportFile, renameFile, deleteFile } from '../service/FileModel';
import { readShortcutEntry } from '../service/StartMenuScanner';
import { LibraryEntry, createEntry, loadLibrary, saveLibrary } from '../service/AppLibraryStore';
import { LocateTarget, importUpsertEntry } from './AppLibraryView';
import { ImagePixelData, extractIcon } from '../service/IconExtractor';
import { SessionController, SessionPhase } from '../service/SessionController';
import { Breakpoint } from '../styles/Breakpoint';

const DOMAIN: number = 0;
const TAG: string = 'WineTongFiles';
// File listing columns: fixed-width size column, and the modification-time
// column only on md+ windows (an sm window is too narrow for four columns).
const SIZE_COLUMN_VP: number = 64;
const TIME_COLUMN_VP: number = 110;
// Upper bound on the NUMBER of decoded icons held in this view's state
// across browsed directories — a count cap, not a byte budget (the
// parser's candidate walk can hand over images up to its 4096-edge guard,
// typically 128-256 px). Once the cap is reached, further directories
// keep the default EXE glyph; the state only shrinks through the
// rename/delete evictions below or the component going away.
const ICON_STATE_LIMIT: number = 256;

export type FilesDrive = 'C' | 'Z';

// A breadcrumb identifies a directory on the current drive.
interface Crumb {
  label: Resource | string;
  drive: FilesDrive;
  relDir: string;
}

// Drive-root chooser card spec (label + description + reachability).
interface DriveCard {
  drive: FilesDrive;
  icon: Resource;
  title: Resource;
}

// Sorts one directory listing for display: directories first, then files by
// case-insensitive name (deterministic order, no locale table — the same
// rule the library page applies). Pure function over the model's FileEntry.
export function sortEntries(entries: FileEntry[]): FileEntry[] {
  return entries.slice(0).sort((a: FileEntry, b: FileEntry): number => {
    if (a.isDir !== b.isDir) {
      return a.isDir ? -1 : 1;
    }
    const an = a.name.toLowerCase();
    const bn = b.name.toLowerCase();
    if (an < bn) return -1;
    if (an > bn) return 1;
    return 0;
  });
}

// True when the entry is a Windows executable (case-insensitive .exe name).
// Pure: menu actions key off this, nothing else.
export function isExeEntry(entry: FileEntry): boolean {
  return !entry.isDir && entry.name.toLowerCase().endsWith('.exe');
}

function isShortcut(entry: FileEntry): boolean {
  return !entry.isDir && entry.name.toLowerCase().endsWith('.lnk');
}

// Appends one listed name to the current relative directory ('' = the root).
export function joinRel(relDir: string, name: string): string {
  return relDir.length === 0 ? name : relDir + '/' + name;
}

// Windows-style drive label for the breadcrumb ('C', '') -> 'C:\'.
export function driveLabel(drive: FilesDrive): string {
  return drive + ':\\';
}

// Human-readable file size: B/KB/MB/GB/TB. Pure.
export function fmtSize(size: number): string {
  if (size < 1024) {
    return size + ' B';
  }
  const units: string[] = ['KB', 'MB', 'GB', 'TB'];
  let value: number = size;
  let unit: number = -1;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit += 1;
  }
  return (value >= 100 ? value.toFixed(0) : value.toFixed(1)) + ' ' + units[unit];
}

// Local-time modification stamp YYYY-MM-DD HH:mm; FileEntry.mtime is in
// seconds (fileIo.statSync) and values <= 0 render as an empty cell. Pure.
export function fmtTime(mtime: number): string {
  if (mtime <= 0) {
    return '';
  }
  const date = new Date(mtime * 1000);
  const p = (v: number): string => (v < 10 ? '0' : '') + v;
  return date.getFullYear() + '-' + p(date.getMonth() + 1) + '-' + p(date.getDate()) +
    ' ' + p(date.getHours()) + ':' + p(date.getMinutes());
}

@CustomDialog
struct FileNameDialog {
  controller?: CustomDialogController;
  initial: string = '';
  creating: boolean = false;
  onDone: (name: string) => void = () => {};
  @State private draft: string = '';

  aboutToAppear(): void {
    this.draft = this.initial;
  }

  build() {
    Column({ space: 14 }) {
      Text(this.creating ? $r('app.string.files_new_directory') : $r('app.string.files_rename_title'))
        .fontSize(16)
        .fontColor($r('app.color.text_primary'))
      TextInput({ text: this.draft, placeholder: $r('app.string.files_rename_hint') })
        .height(38)
        .onChange((value: string) => {
          this.draft = value;
        })
      Row({ space: 10 }) {
        Button($r('app.string.dialog_cancel'))
          .layoutWeight(1)
          .backgroundColor($r('app.color.control_background'))
          .fontColor($r('app.color.text_primary'))
          .onClick(() => {
            this.controller?.close();
          })
        Button(this.creating ? $r('app.string.files_create') : $r('app.string.files_rename_confirm'))
          .layoutWeight(1)
          .onClick(() => {
            this.onDone(this.draft);
            this.controller?.close();
          })
      }
      .width('100%')
    }
    .padding(20)
    .backgroundColor($r('app.color.overlay_background'))
    .borderRadius(12)
  }
}

@Component
export struct FilesView {
  // Breakpoint drives the time column (hidden on sm windows); desktopActive
  // is flipped once an accepted Launch reply arrives (the container then
  // covers the launcher and hands focus to the guest surface).
  @Consume bp: Breakpoint;
  @Consume desktopActive: boolean;
  @Consume nav: string;
  // Locate hand-off from the library page: consumed on entry (and on change
  // while mounted), then cleared — open the target directory and reveal the
  // entry it names when that entry is visible in the listing.
  @Consume @Watch('onLocate') filesLocate: LocateTarget | null;
  // Launch replies arrive through the desktop view's 32 ms tick; the watcher
  // turns the structured reply state into this page's outcome.
  @Consume @Watch('onSessionEvent') session: SessionController;
  @State drive: FilesDrive = 'C';
  @State relDir: string = '';
  @State entries: FileEntry[] = [];
  // True when the last listDir returned null (the channel is inaccessible —
  // a stale Z grant or an IO failure). Distinct from an empty directory.
  @State loadFailed: boolean = false;
  // Z-drive reachability for the location switcher.
  @State zReady: boolean = false;
  @State importing: boolean = false;
  @State pasting: boolean = false;
  @StorageLink('winetong.fileTransfer') transfer: FileTransfer | null = null;
  // Folder-import progress ("settled/total"); only rendered while importing.
  @State importProgress: string = '';
  // Re-entry guard for the export save dialog (rapid taps must not stack
  // dialogs), the same pattern as importing.
  @State exporting: boolean = false;
  // Absolute path of the EXE awaiting its Launch reply (doubles as the
  // re-entry guard).
  @State launchingPath: string = '';
  // Entry name to reveal after a locate hand-off (row highlight + scroll).
  @State highlightName: string = '';
  // Decoded program icons keyed by absolute path (Task M2-3), filled by the
  // async extractor; Map.set is observed so an arriving icon re-renders its
  // row. Guard set for the scheduling side, plain (no rendering impact).
  @State iconMap: Map<string, ImagePixelData> = new Map<string, ImagePixelData>();
  private iconScheduled: Set<string> = new Set<string>();
  private listScroller: Scroller = new Scroller();
  private crumbScroller: Scroller = new Scroller();
  // request_id of this page's in-flight launch; replies for any other id
  // only advance bookkeeping.
  private pendingLaunchRequest: number = -1;
  private seenReplySerial: number = -1;
  private seenPhase: SessionPhase = SessionPhase.Starting;
  private renameController: CustomDialogController | null = null;

  aboutToAppear(): void {
    this.zReady = this.probeZ();
    this.seenReplySerial = this.session.launchReplySerial;
    this.seenPhase = this.session.phase;
    if (this.filesLocate === null) {
      this.load();
    } else {
      this.consumeLocate();
    }
  }

  private hostContext(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  // Raw localized text for composing dynamic dialog bodies (file-name lists).
  private text(res: Resource): string {
    return this.hostContext().resourceManager.getStringSync(res);
  }

  // -- Navigation ---------------------------------------------------------------

  // Host-side root of the drive being browsed (the same roots the library
  // page validates against; an empty Z root means no grant yet).
  private driveRoot(drive: FilesDrive): string {
    return drive === 'C' ? this.session.driveCRoot(this.hostContext()) : this.session.driveZRoot();
  }

  // Absolute host path of the current directory (or of one listed entry).
  private currentDirAbs(): string {
    const root = this.driveRoot(this.drive);
    return this.relDir.length === 0 ? root : root + '/' + this.relDir;
  }

  private absPath(name: string): string {
    const dir = this.currentDirAbs();
    return dir + '/' + name;
  }

  // Synchronous Z reachability probe for the root card: an unset root or a
  // failing listing both mean the authorization entry, never an error.
  private probeZ(): boolean {
    return listDir(this.session.driveZRoot(), '') !== null;
  }

  private openDrive(drive: FilesDrive, relDir: string): void {
    this.drive = drive;
    this.relDir = relDir;
    this.load();
  }

  private enterDir(name: string): void {
    this.clearHighlight();
    this.openDrive(this.drive, joinRel(this.relDir, name));
  }

  private goUp(): void {
    if (this.relDir.length === 0) return;
    const slash = this.relDir.lastIndexOf('/');
    this.relDir = slash > 0 ? this.relDir.substring(0, slash) : '';
    this.clearHighlight();
    this.load();
  }

  // Refreshes the current directory listing. A null result keeps the old
  // contract: channel inaccessible (loadFailed), never a silent blank list.
  private load(): void {
    const root = this.driveRoot(this.drive);
    const result = listDir(root, this.relDir);
    if (result === null) {
      hilog.warn(DOMAIN, TAG, 'listDir failed for %{public}s drive %{public}s rel %{public}s',
        root, this.drive, this.relDir);
      this.loadFailed = true;
      this.entries = [];
      if (this.drive === 'Z' && this.relDir.length === 0) {
        this.zReady = false;
      }
      return;
    }
    this.loadFailed = false;
    this.entries = sortEntries(result);
    if (this.drive === 'Z' && this.relDir.length === 0) {
      this.zReady = true;
    }
    this.revealHighlight();
    this.scheduleIcons();
  }

  // Program icon extraction for the listed EXE rows (Task M2-3, the
  // WineHua reference's post-list scheduling semantics): requested once per
  // path per session, async and deduped — the row builder never parses
  // synchronously; it renders the default glyph until the decoded icon
  // lands in iconMap (Map.set is observed) and the row key changes. The
  // extractor dedupes per file identity (cache key + in-flight map); this
  // set guards the scheduling side across repeated loads.
  private scheduleIcons(): void {
    for (const entry of this.entries) {
      if (!isExeEntry(entry)) {
        continue;
      }
      const abs = this.absPath(entry.name);
      if (this.iconMap.has(abs) || this.iconScheduled.has(abs)) {
        continue;
      }
      if (this.iconMap.size + this.iconScheduled.size >= ICON_STATE_LIMIT) {
        return; // bounded icon state; further directories keep the glyph
      }
      this.iconScheduled.add(abs);
      extractIcon(this.hostContext(), abs)
        .then((icon: ImagePixelData | null) => {
          this.iconScheduled.delete(abs);
          if (icon !== null) {
            this.iconMap.set(abs, icon);
          }
        })
        .catch((_error: Error) => {
          // extractIcon never rejects; this only keeps a framework error
          // from surfacing as an unhandled rejection.
          this.iconScheduled.delete(abs);
        });
    }
  }

  // -- Locate hand-off ------------------------------------------------------------

  private consumeLocate(): void {
    const target = this.filesLocate;
    if (target === null) {
      return;
    }
    this.filesLocate = null;
    this.highlightName = target.entryName !== undefined ? target.entryName : '';
    this.openDrive(target.drive, target.relativeDir);
  }

  private onLocate(): void {
    this.consumeLocate();
  }

  private clearHighlight(): void {
    this.highlightName = '';
  }

  private isHighlighted(entry: FileEntry): boolean {
    return this.highlightName.length > 0 && entry.name === this.highlightName;
  }

  // Scrolls the highlighted row into view once the new listing is on screen;
  // a target outside the viewport (vanished file) just keeps the highlight
  // unset and the list untouched.
  private revealHighlight(): void {
    if (this.highlightName.length === 0) {
      return;
    }
    const index = this.entries.findIndex((entry: FileEntry): boolean =>
      entry.name === this.highlightName);
    if (index < 0) {
      this.highlightName = '';
      return;
    }
    const target = index;
    setTimeout(() => {
      try {
        this.listScroller.scrollToIndex(target, false);
      } catch (_) {
      }
    }, 100);
  }

  // -- Launch ---------------------------------------------------------------------

  // Same flow as the library page: phase gate first, then a fresh
  // reachability check (the listing may be stale), then the Launch frame.
  private async launchEntry(name: string): Promise<void> {
    if (this.launchingPath.length > 0) {
      return; // one launch in flight; repeated clicks must not stack frames
    }
    if (this.session.phase === SessionPhase.Starting) {
      promptAction.showToast({ message: $r('app.string.library_wine_starting') });
      return;
    }
    if (this.session.phase !== SessionPhase.Desktop) {
      promptAction.showToast({ message: $r('app.string.library_wine_down') });
      return;
    }
    const abs = this.absPath(name);
    try {
      if (!fileIo.accessSync(abs)) {
        promptAction.showToast({ message: $r('app.string.library_launch_err_not_found') });
        return;
      }
    } catch (_) {
      promptAction.showToast({ message: $r('app.string.library_launch_err_not_found') });
      return;
    }
    const drive = this.drive;
    const relative = joinRel(this.relDir, name);
    if (name.toLowerCase().endsWith('.lnk')) {
      const shortcut = await readShortcutEntry(this.driveRoot(drive), relative, this.driveRoot('C'), this.driveRoot('Z'));
      if (shortcut === null) {
        promptAction.showToast({ message: $r('app.string.files_shortcut_unavailable') });
        return;
      }
      this.sendFileLaunch(abs, shortcut.relativePath, shortcut.drive, shortcut.name, shortcut.args, shortcut.workdir);
      return;
    }
    this.sendFileLaunch(abs, relative, drive, name);
  }

  private openDirectoryInWine(): void {
    this.sendFileLaunch(this.currentDirAbs(), this.relDir, this.drive, driveLabel(this.drive), [], '', true);
  }

  private sendFileLaunch(abs: string, relative: string, drive: FilesDrive, name: string,
    args: string[] = [], workdir: string = '', directory: boolean = false): void {
    if (this.launchingPath.length > 0 || abs.length === 0) return;
    if (this.session.phase !== SessionPhase.Desktop) {
      promptAction.showToast({ message: this.session.phase === SessionPhase.Starting ?
        $r('app.string.library_wine_starting') : $r('app.string.library_wine_down') });
      return;
    }
    const requestId = this.session.sendLaunch(relative, drive === 'Z', name, args, workdir, 0, 0, directory);
    if (requestId < 0) {
      promptAction.showToast({ message: $r('app.string.library_launch_err_generic') });
      return;
    }
    hilog.info(DOMAIN, TAG, 'Launch sent id=%{public}d path=%{public}s', requestId, abs);
    this.pendingLaunchRequest = requestId;
    this.launchingPath = abs;
  }

  private onSessionEvent(): void {
    if (this.session.launchReplySerial !== this.seenReplySerial) {
      this.seenReplySerial = this.session.launchReplySerial;
      this.settleLaunchReply();
    }
    if (this.launchingPath.length > 0 && this.session.phase !== SessionPhase.Desktop) {
      // The session went down before the guest answered; the reply can never
      // arrive, so stop the waiting state instead of a stuck row.
      this.launchingPath = '';
      this.pendingLaunchRequest = -1;
      promptAction.showToast({ message: $r('app.string.library_launch_err_generic') });
    }
    if (this.seenPhase !== this.session.phase) {
      this.seenPhase = this.session.phase;
      this.zReady = this.probeZ();
      this.load();
    }
  }

  private settleLaunchReply(): void {
    if (this.launchingPath.length === 0 || this.session.launchReplyId !== this.pendingLaunchRequest) {
      return;
    }
    const launchedPath = this.launchingPath;
    const requestId = this.pendingLaunchRequest;
    this.launchingPath = '';
    this.pendingLaunchRequest = -1;
    if (!this.session.launchAccepted) {
      hilog.warn(DOMAIN, TAG, 'Launch rejected id=%{public}d kind=%{public}s path=%{public}s',
        requestId, this.session.launchErrorKind, launchedPath);
      this.showLaunchError(this.session.launchErrorKind);
      return;
    }
    hilog.info(DOMAIN, TAG, 'Launch accepted id=%{public}d path=%{public}s', requestId, launchedPath);
    // Accepted: reveal the desktop branch. The container forces one full
    // frame and takes the focus back on its next tick.
    this.desktopActive = true;
  }

  private launchErrorText(kind: string): Resource {
    if (kind === 'not_found') {
      return $r('app.string.library_launch_err_not_found');
    }
    if (kind === 'busy') {
      return $r('app.string.library_launch_err_busy');
    }
    if (kind === 'einval') {
      return $r('app.string.library_launch_err_invalid');
    }
    if (kind === 'unsupported') {
      return $r('app.string.library_launch_err_unsupported');
    }
    return $r('app.string.library_launch_err_generic');
  }

  private showLaunchError(kind: string): void {
    AlertDialog.show({
      title: $r('app.string.library_launch_err_generic'),
      message: this.launchErrorText(kind),
      primaryButton: {
        value: $r('app.string.dialog_ok'),
        action: () => {}
      }
    });
  }

  // -- Add to library ----------------------------------------------------------------

  // 加入应用库: the current drive plus the entry's relative path become a
  // library entry (Z entries carry drive 'Z'). One read-modify-persist pass;
  // importUpsertEntry keeps an already-tracked path's metadata untouched, so
  // re-adding never resets rename/favorite/recency (the same rule the
  // library import applies).
  private addToLibrary(name: string): void {
    const drive = this.drive;
    const entry = createEntry(drive, joinRel(this.relDir, name), name, 'located');
    if (entry === null) {
      hilog.warn(DOMAIN, TAG, 'Rejected library add for %{public}s rel %{public}s', name, this.relDir);
      return;
    }
    let library: LibraryEntry[] = loadLibrary(this.hostContext());
    if (library.some((candidate: LibraryEntry): boolean => candidate.id === entry.id)) {
      promptAction.showToast({ message: $r('app.string.files_add_exists') });
      return;
    }
    library = importUpsertEntry(library, entry);
    if (!saveLibrary(this.hostContext(), library)) {
      promptAction.showToast({ message: $r('app.string.library_save_failed') });
      return;
    }
    hilog.info(DOMAIN, TAG, 'Added to library %{public}s', entry.id);
    promptAction.showToast({ message: $r('app.string.files_add_done') });
  }

  // -- Export --------------------------------------------------------------------------

  // exportFile's boolean is one channel for "saved" and "dialog canceled or
  // copy failed": a cancel must stay silent, and the model already logs real
  // failures, so only success surfaces a toast.
  private async exportEntry(name: string): Promise<void> {
    if (this.exporting) {
      return; // one save dialog at a time
    }
    this.exporting = true;
    try {
      const saved = await exportFile(this.hostContext(), this.absPath(name));
      if (saved) {
        promptAction.showToast({ message: $r('app.string.files_export_done') });
      }
    } finally {
      this.exporting = false;
    }
  }

  // -- Import ---------------------------------------------------------------------------

  // Import lands in the directory being browsed (the C root, one of its
  // subdirectories, or the Z root). Per-file conflicts and read failures are
  // never auto-resolved — they surface in one dialog, same as the library.
  // The destRoot here is always a listed directory (non-empty, no '..'), so
  // importFromPicker's invalid-destination branch (which reports like a
  // cancel) is unreachable from this page.
  private async importHere(): Promise<void> {
    if (this.importing) {
      return;
    }
    const destRoot = this.currentDirAbs();
    if (destRoot.length === 0) {
      return;
    }
    this.importing = true;
    try {
      const result = await importFromPicker(this.hostContext(), destRoot);
      if (result === null) {
        // Picker channel failure — not a user cancel; say so.
        promptAction.showToast({ message: $r('app.string.library_import_failed') });
        return;
      }
      if (result.total === 0) {
        return; // picker canceled
      }
      const conflicts: string[] = [];
      const skipped: string[] = [];
      let imported: number = 0;
      for (const item of result.items) {
        if (item.state === 'ok') {
          imported += 1;
        } else if (item.state === 'conflict') {
          conflicts.push(item.name);
        } else {
          skipped.push(item.name);
        }
      }
      hilog.info(DOMAIN, TAG, 'Import into %{public}s total=%{public}d ok=%{public}d conflict=%{public}d skipped=%{public}d',
        destRoot, result.total, imported, conflicts.length, skipped.length);
      this.load();
      if (imported > 0) {
        promptAction.showToast({ message: $r('app.string.files_import_done', imported) });
      }
      if (conflicts.length > 0 || skipped.length > 0) {
        this.showImportConflicts(conflicts, skipped);
      }
    } finally {
      this.importing = false;
    }
  }

  private showImportConflicts(conflicts: string[], skipped: string[]): void {
    const lines: string[] = [];
    if (conflicts.length > 0) {
      lines.push(this.text($r('app.string.files_import_conflict_prefix')));
      for (const name of conflicts) {
        lines.push(name);
      }
    }
    if (skipped.length > 0) {
      lines.push(this.text($r('app.string.library_import_skipped_prefix')));
      for (const name of skipped) {
        lines.push(name);
      }
    }
    AlertDialog.show({
      title: $r('app.string.files_import_conflict_title'),
      message: lines.join('\n'),
      primaryButton: {
        value: $r('app.string.dialog_ok'),
        action: () => {}
      }
    });
  }

  // Folder import (the menu's second entry): the directory picker grants the
  // picked folder's tree, the model copies it under destRoot/<folderName>
  // with the relative structure preserved. Same result contract as
  // importHere: null = picker/channel failure (one toast), a result object =
  // a completed run (per-file conflicts and skips surface in the shared
  // dialog; an empty folder is a legitimate run and says so), a canceled
  // picker (folderName '') stays silent. A folder of the same name already
  // in the destination is never merged or renamed — one toast, the caller
  // (user) decides, same policy as per-file conflicts.
  private async importFolderHere(): Promise<void> {
    if (this.importing) {
      return;
    }
    const destRoot = this.currentDirAbs();
    if (destRoot.length === 0) {
      return;
    }
    this.importing = true;
    this.importProgress = '';
    try {
      const result = await importFolderFromPicker(this.hostContext(), destRoot,
        (settled: number, total: number): void => {
          this.importProgress = settled + '/' + total;
        });
      if (result === null) {
        // Picker channel failure — not a user cancel; say so.
        promptAction.showToast({ message: $r('app.string.library_import_failed') });
        return;
      }
      if (result.folderName.length === 0) {
        return; // picker canceled
      }
      if (result.rootConflict) {
        promptAction.showToast({
          message: $r('app.string.files_import_folder_exists', result.folderName)
        });
        return;
      }
      const conflicts: string[] = [];
      const skipped: string[] = [];
      let imported: number = 0;
      for (const item of result.items) {
        if (item.state === 'ok') {
          imported += 1;
        } else if (item.state === 'conflict') {
          conflicts.push(item.name);
        } else {
          skipped.push(item.name);
        }
      }
      hilog.info(DOMAIN, TAG,
        'Folder import into %{public}s folder %{public}s total=%{public}d ok=%{public}d conflict=%{public}d skipped=%{public}d',
        destRoot, result.folderName, result.total, imported, conflicts.length, skipped.length);
      if (this.currentDirAbs() === destRoot && conflicts.length === 0 && skipped.length === 0) {
        this.enterDir(result.folderName);
      } else {
        this.load();
      }
      if (imported > 0) {
        promptAction.showToast({ message: $r('app.string.files_import_done', imported) });
      } else if (conflicts.length === 0 && skipped.length === 0) {
        promptAction.showToast({ message: $r('app.string.files_import_folder_empty') });
      }
      if (conflicts.length > 0 || skipped.length > 0) {
        this.showImportConflicts(conflicts, skipped);
      }
    } finally {
      this.importing = false;
      this.importProgress = '';
    }
  }

  private openNewDirectory(): void {
    const root = this.driveRoot(this.drive);
    const directory = this.relDir;
    this.renameController = new CustomDialogController({
      builder: FileNameDialog({ creating: true, onDone: (name: string) => {
        this.createDirectory(root, directory, name.trim());
      } }),
      autoCancel: true
    });
    this.renameController.open();
  }

  private async createDirectory(root: string, directory: string, name: string): Promise<void> {
    const result = await createDriveDirectory(root, directory, name);
    if (result === 'ok') this.load();
    else promptAction.showToast({ message: result === 'conflict' ? $r('app.string.files_rename_exists') :
      $r('app.string.files_create_failed') });
  }

  private setTransfer(entry: FileEntry, cut: boolean): void {
    this.transfer = { root: this.driveRoot(this.drive), directory: this.relDir, name: entry.name, cut: cut };
    promptAction.showToast({ message: cut ? $r('app.string.files_cut_ready') : $r('app.string.files_copy_ready') });
  }

  private async paste(): Promise<void> {
    const transfer = this.transfer;
    if (transfer === null || this.pasting || this.importing || this.loadFailed) return;
    this.pasting = true;
    try {
      const result = await pasteDriveEntry(transfer, this.driveRoot(this.drive), this.relDir);
      if (result === 'ok' || result === 'copied') {
        if (transfer.cut && this.transfer === transfer) this.transfer = null;
        this.iconMap.delete(this.absPath(transfer.name));
        this.iconScheduled.delete(this.absPath(transfer.name));
        this.load();
      }
      let message: Resource = $r('app.string.files_paste_failed');
      if (result === 'ok') message = $r('app.string.files_paste_done');
      if (result === 'copied') message = $r('app.string.files_cut_kept');
      if (result === 'conflict') message = $r('app.string.files_rename_exists');
      promptAction.showToast({ message: message });
    } finally {
      this.pasting = false;
    }
  }

  // -- Rename ------------------------------------------------------------------------

  private openRename(name: string): void {
    this.renameController = new CustomDialogController({
      builder: FileNameDialog({
        initial: name,
        onDone: (newName: string) => {
          this.applyRename(name, newName);
        }
      }),
      autoCancel: true
    });
    this.renameController.open();
  }

  // Validated rename: an empty name and an existing target surface their own
  // messages, then FileModel.renameFile is authoritative — false means the
  // rename failed (including a target created in between) and the failure
  // toast says so. A successful rename refreshes the listing.
  private applyRename(name: string, newName: string): void {
    const trimmed = newName.trim();
    if (trimmed.length === 0) {
      promptAction.showToast({ message: $r('app.string.library_rename_empty') });
      return;
    }
    if (trimmed === name) {
      return;
    }
    const target = this.currentDirAbs() + '/' + trimmed;
    try {
      if (fileIo.accessSync(target)) {
        promptAction.showToast({ message: $r('app.string.files_rename_exists') });
        return;
      }
    } catch (_) {
      // No target under that name — proceed with the rename.
    }
    if (!renameFile(this.absPath(name), trimmed)) {
      promptAction.showToast({ message: $r('app.string.files_rename_failed') });
      return;
    }
    hilog.info(DOMAIN, TAG, 'Renamed %{public}s -> %{public}s in %{public}s', name, trimmed, this.relDir);
    // The old path's decoded icon belongs to the old name: drop it so the
    // renamed row requests its own (the extractor keys by file identity).
    this.iconMap.delete(this.absPath(name));
    this.iconScheduled.delete(this.absPath(name));
    this.load();
  }

  // -- Delete ---------------------------------------------------------------------------

  // Deletion ALWAYS requires this confirm dialog — this page owns the delete
  // semantic. FileModel.deleteFile never recurses: a non-empty directory
  // fails and the failure toast says so, which the dialog text pre-warns.
  private confirmDelete(entry: FileEntry): void {
    if (entry.isDir) {
      AlertDialog.show({
        title: $r('app.string.files_delete_dir_title'),
        message: $r('app.string.files_delete_dir_message', entry.name),
        primaryButton: {
          value: $r('app.string.dialog_cancel'),
          action: () => {}
        },
        secondaryButton: {
          value: $r('app.string.files_menu_delete'),
          fontColor: $r('app.color.danger'),
          action: () => {
            this.applyDelete(entry.name);
          }
        }
      });
      return;
    }
    AlertDialog.show({
      title: $r('app.string.files_delete_file_title'),
      message: $r('app.string.files_delete_file_message', entry.name),
      primaryButton: {
        value: $r('app.string.dialog_cancel'),
        action: () => {}
      },
      secondaryButton: {
        value: $r('app.string.files_menu_delete'),
        fontColor: $r('app.color.danger'),
        action: () => {
          this.applyDelete(entry.name);
        }
      }
    });
  }

  private applyDelete(name: string): void {
    if (!deleteFile(this.absPath(name))) {
      promptAction.showToast({ message: $r('app.string.files_delete_failed') });
      return;
    }
    hilog.info(DOMAIN, TAG, 'Deleted %{public}s in %{public}s', name, this.relDir);
    if (this.highlightName === name) {
      this.clearHighlight();
    }
    // A later file with the same name must not inherit the deleted one's
    // icon: the state is keyed by path, so drop it with the file.
    this.iconMap.delete(this.absPath(name));
    this.iconScheduled.delete(this.absPath(name));
    this.load();
  }

  // -- Breadcrumb -------------------------------------------------------------------------

  private crumbs(): Crumb[] {
    const drive = this.drive;
    const out: Crumb[] = [{ label: driveLabel(drive), drive, relDir: '' }];
    let rel = '';
    const parts = this.relDir.split('/');
    for (const part of parts) {
      if (part.length === 0) {
        continue;
      }
      rel = rel.length === 0 ? part : rel + '/' + part;
      out.push({ label: part, drive: drive, relDir: rel });
    }
    return out;
  }

  private isCurrentCrumb(crumb: Crumb): boolean {
    return crumb.drive === this.drive && crumb.relDir === this.relDir;
  }

  private jumpToCrumb(crumb: Crumb): void {
    this.clearHighlight();
    this.openDrive(crumb.drive, crumb.relDir);
  }

  private driveCards(): DriveCard[] {
    return [
      {
        drive: 'C',
        icon: $r('sys.symbol.archivebox'),
        title: $r('app.string.files_drive_c_title')
      },
      {
        drive: 'Z',
        icon: $r('sys.symbol.folder_fill'),
        title: $r('app.string.files_drive_z_title')
      }
    ];
  }

  // -- Builders -----------------------------------------------------------------------------

  @Builder
  importMenu() {
    Menu() {
      MenuItem({ content: $r('app.string.files_new_directory') })
        .enabled(!this.loadFailed && !this.importing && !this.pasting)
        .onClick(() => { this.openNewDirectory(); })
      MenuItem({ content: $r('app.string.files_paste') })
        .enabled(this.transfer !== null && !this.loadFailed && !this.importing && !this.pasting)
        .onClick(() => { this.paste(); })
      MenuItem({ content: $r('app.string.files_import_files') })
        .enabled(!this.loadFailed && !this.importing && !this.pasting)
        .onClick(() => { this.importHere(); })
      MenuItem({ content: $r('app.string.files_open_in_wine') })
        .enabled(!this.loadFailed && this.launchingPath.length === 0)
        .onClick(() => { this.openDirectoryInWine(); })
      MenuItem({ content: $r('app.string.files_refresh') })
        .onClick(() => { this.load(); })
    }
  }

  @Builder
  breadcrumb() {
    Row({ space: 8 }) {
      Button({ type: ButtonType.Normal }) {
        SymbolGlyph($r('sys.symbol.chevron_left'))
          .fontSize(17)
          .fontColor([this.relDir.length > 0 ? $r('app.color.text_primary') : $r('app.color.text_disabled')])
      }
      .width(44)
      .height(42)
      .padding(0)
      .borderRadius(8)
      .backgroundColor($r('app.color.control_background'))
      .enabled(this.relDir.length > 0)
      .accessibilityText($r('app.string.files_parent'))
      .onClick(() => { this.goUp(); })
      Scroll(this.crumbScroller) {
        Row({ space: 2 }) {
          ForEach(this.crumbs(), (crumb: Crumb, idx: number) => {
            if (idx > 0) {
              Text('›').fontSize(15).fontColor($r('app.color.text_secondary'))
            }
            Text(crumb.label)
              .fontSize(13)
              .height(42)
              .padding({ left: 6, right: 6 })
              .fontColor(this.isCurrentCrumb(crumb) ? $r('app.color.text_primary') : $r('app.color.text_secondary'))
              .fontWeight(this.isCurrentCrumb(crumb) ? FontWeight.Medium : FontWeight.Normal)
              .onClick(() => { this.jumpToCrumb(crumb); })
          }, (crumb: Crumb): string => crumb.drive + '|' + crumb.relDir + '|' +
            (this.isCurrentCrumb(crumb) ? '1' : '0'))
        }
        .flexShrink(0)
        .onAreaChange(() => { this.crumbScroller.scrollEdge(Edge.End); })
      }
      .scrollable(ScrollDirection.Horizontal)
      .scrollBar(BarState.Off)
      .align(Alignment.Start)
      .height(42)
      .layoutWeight(1)
      if (this.importing || this.pasting) {
        LoadingProgress().width(20).height(20).color($r('app.color.accent'))
        if (this.importProgress.length > 0) {
          Text(this.importProgress).fontSize(12).fontColor($r('app.color.text_secondary'))
        }
      } else {
        Button($r('app.string.files_import_folder'), { type: ButtonType.Normal })
          .height(42)
          .fontSize(13)
          .padding({ left: 12, right: 12 })
          .borderRadius(9)
          .backgroundColor($r('app.color.action_primary'))
          .fontColor($r('app.color.action_text'))
          .enabled(!this.loadFailed)
          .onClick(() => { this.importFolderHere(); })
      }
      Button({ type: ButtonType.Normal }) {
        SymbolGlyph($r('sys.symbol.dot_grid_1x2'))
          .fontSize(19)
          .fontColor([$r('app.color.text_primary')])
      }
      .width(44)
      .height(42)
      .padding(0)
      .borderRadius(9)
      .backgroundColor($r('app.color.control_background'))
      .accessibilityText($r('app.string.files_more_import'))
      .bindMenu(this.importMenu(), { modalMode: ModalMode.TARGET_WINDOW })
    }
    .width('100%')
  }

  @Builder
  locations() {
    Flex({ direction: this.bp === 'lg' ? FlexDirection.Column : FlexDirection.Row }) {
      ForEach(this.driveCards(), (card: DriveCard) => {
        Button({ type: ButtonType.Normal }) {
          Row({ space: 8 }) {
            SymbolGlyph(card.icon)
              .fontSize(19)
              .fontColor([this.drive === card.drive ? $r('app.color.accent') : $r('app.color.text_secondary')])
            Column({ space: 4 }) {
              Text(card.title)
                .fontSize(13)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_primary'))
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
              Text(card.drive === 'Z' && !this.zReady ?
                $r('app.string.files_z_unauthorized') : driveLabel(card.drive))
                .fontSize(11)
                .fontColor($r('app.color.text_secondary'))
                .maxLines(1)
            }
            .alignItems(HorizontalAlign.Start)
            .layoutWeight(1)
          }
          .width('100%')
          .padding({ left: 10, right: 10 })
        }
        .layoutWeight(this.bp === 'lg' ? 0 : 1)
        .width(this.bp === 'lg' ? '100%' : 0)
        .height(58)
        .padding(0)
        .margin(this.bp === 'lg' ? { bottom: 8 } : { right: 4, left: 4 })
        .borderRadius(10)
        .border({ width: 1, color: $r('app.color.divider') })
        .backgroundColor(this.drive === card.drive ? $r('app.color.selected_background') : $r('app.color.card_background'))
        .accessibilityText(card.title)
        .accessibilitySelected(this.drive === card.drive)
        .onClick(() => { this.clearHighlight(); this.openDrive(card.drive, ''); })
      }, (card: DriveCard): string => card.drive)
    }
    .width(this.bp === 'lg' ? 148 : '100%')
    .height(this.bp === 'lg' ? '100%' : 64)
  }

  @Builder
  emptyDir() {
    Column({ space: 10 }) {
      SymbolGlyph($r('sys.symbol.folder_fill'))
        .fontSize(46)
        .fontColor([$r('app.color.text_secondary')])
      Text($r('app.string.files_empty_dir'))
        .fontSize(15)
        .fontColor($r('app.color.text_secondary'))
    }
    .width('100%')
    .layoutWeight(1)
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.Center)
    .padding(24)
  }

  // Channel-inaccessible state. On the Z root this is the authorization
  // entry (same content as the chooser card); everywhere else it is a
  // readable failure with a retry — never a silent blank list.
  @Builder
  unreachableState() {
    Column({ space: 12 }) {
      SymbolGlyph($r('sys.symbol.folder_fill'))
        .fontSize(46)
        .fontColor([$r('app.color.text_secondary')])
      if (this.drive === 'Z' && this.relDir.length === 0) {
        Text($r('app.string.files_z_unauthorized'))
          .fontSize(16)
          .fontColor($r('app.color.text_primary'))
        Text($r('app.string.files_z_unauthorized_desc'))
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .textAlign(TextAlign.Center)
      } else {
        Text($r('app.string.files_unreachable_title'))
          .fontSize(16)
          .fontColor($r('app.color.text_primary'))
      }
      if (this.drive === 'Z' && this.relDir.length === 0) {
        Button($r('app.string.nav_settings'))
          .onClick(() => { this.nav = 'settings'; })
      } else {
        Button($r('app.string.retry'))
          .onClick(() => { this.load(); })
      }

    }
    .width('100%')
    .layoutWeight(1)
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.Center)
    .padding(24)
  }

  // Entry menu (long-press, right-click and the visible more button all open
  // it): EXE rows get Run and Add to library, ordinary files get Export,
  // every entry gets Rename and Delete (delete confirms first).
  @Builder
  entryMenu(entry: FileEntry) {
    Menu() {
      if (isExeEntry(entry) || isShortcut(entry)) {
        MenuItem({ content: $r('app.string.files_menu_run') })
          .onClick(() => {
            this.launchEntry(entry.name);
          })
      }
      if (isExeEntry(entry)) {
        MenuItem({ content: $r('app.string.files_menu_add_library') })
          .onClick(() => {
            this.addToLibrary(entry.name);
          })
      } else if (!entry.isDir) {
        MenuItem({ content: $r('app.string.files_menu_export') })
          .onClick(() => {
            this.exportEntry(entry.name);
          })
      }
      MenuItem({ content: $r('app.string.files_copy') })
        .enabled(!this.pasting && !this.importing)
        .onClick(() => { this.setTransfer(entry, false); })
      MenuItem({ content: $r('app.string.files_cut') })
        .enabled(!this.pasting && !this.importing)
        .onClick(() => { this.setTransfer(entry, true); })
      MenuItem({ content: $r('app.string.files_menu_rename') })
        .enabled(!this.pasting)
        .onClick(() => {
          this.openRename(entry.name);
        })
      MenuItem({ content: $r('app.string.files_menu_delete') })
        .enabled(!this.pasting)
        .contentFontColor($r('app.color.danger'))
        .onClick(() => {
          this.confirmDelete(entry);
        })
    }
  }

  // Visible more-actions entry on touch (the same menu the long-press and
  // right-click gestures open).
  @Builder
  moreButton(entry: FileEntry) {
    Button() {
      SymbolGlyph($r('sys.symbol.dot_grid_1x2'))
        .fontSize(18)
        .fontColor([$r('app.color.text_secondary')])
    }
    .width(32)
    .height(32)
    .backgroundColor(Color.Transparent)
    .bindMenu(this.entryMenu(entry), { modalMode: ModalMode.TARGET_WINDOW })
  }

  @Builder
  entryRow(entry: FileEntry) {
    Row({ space: 10 }) {
      if (isExeEntry(entry) && this.iconMap.has(this.absPath(entry.name))) {
        Image((this.iconMap.get(this.absPath(entry.name)) as ImagePixelData).pixelMap)
          .width(30)
          .height(30)
          .objectFit(ImageFit.Contain)
          .draggable(false)
      } else {
        SymbolGlyph(isExeEntry(entry) ? $r('sys.symbol.square_grid_2x2') :
          entry.isDir ? $r('sys.symbol.folder_fill') : $r('sys.symbol.doc'))
          .fontSize(22)
          .fontColor([entry.isDir ? $r('app.color.accent') : $r('app.color.text_secondary')])
          .width(30)
      }
      Text(entry.name)
        .fontSize(15)
        .fontColor($r('app.color.text_primary'))
        .maxLines(1)
        .textOverflow({ overflow: TextOverflow.Ellipsis })
        .layoutWeight(1)
      if (entry.isDir) {
        SymbolGlyph($r('sys.symbol.chevron_right'))
          .fontSize(20)
          .fontColor([$r('app.color.text_secondary')])
      } else {
        Text(fmtSize(entry.size))
          .fontSize(11)
          .fontColor($r('app.color.text_secondary'))
          .width(SIZE_COLUMN_VP)
          .textAlign(TextAlign.End)
          .maxLines(1)
        if (this.bp !== 'sm') {
          Text(fmtTime(entry.mtime))
            .fontSize(11)
            .fontColor($r('app.color.text_secondary'))
            .width(TIME_COLUMN_VP)
            .textAlign(TextAlign.End)
            .maxLines(1)
        }
        if (isExeEntry(entry) || isShortcut(entry)) {
          if (this.launchingPath === this.absPath(entry.name)) {
            LoadingProgress()
              .width(24)
              .height(24)
              .color($r('app.color.text_primary'))
          } else {
            Button() {
              SymbolGlyph($r('sys.symbol.play'))
                .fontSize(20)
                .fontColor([$r('app.color.text_primary')])
            }
            .width(32)
            .height(32)
            .backgroundColor(Color.Transparent)
            .onClick(() => {
              this.launchEntry(entry.name);
            })
          }
        }
      }
      this.moreButton(entry)
    }
    .width('100%')
    .height(54)
    .padding({ left: 14, right: 10 })
    .borderRadius(8)
    .backgroundColor(this.isHighlighted(entry) ?
      $r('app.color.selected_background') : $r('app.color.card_background'))
    .alignItems(VerticalAlign.Center)
    .onClick(() => {
      if (entry.isDir) {
        this.enterDir(entry.name);
      }
    })
    .bindContextMenu(this.entryMenu(entry), ResponseType.LongPress,
      { modalMode: ModalMode.TARGET_WINDOW })
    .bindContextMenu(this.entryMenu(entry), ResponseType.RightClick,
      { modalMode: ModalMode.TARGET_WINDOW })
  }

  private entryKey(entry: FileEntry): string {
    // Display fields travel in the ForEach key (plain object properties: an
    // unchanged key would keep stale rows across a refresh/rename), plus the
    // highlight, launch-wait and icon states that change row rendering.
    return entry.name + '|' + (entry.isDir ? '1' : '0') + '|' + entry.size + '|' +
      entry.mtime + '|' + (this.isHighlighted(entry) ? '1' : '0') +
      '|' + (this.launchingPath === this.absPath(entry.name) ? '1' : '0') +
      '|' + (isExeEntry(entry) && this.iconMap.has(this.absPath(entry.name)) ? '1' : '0');
  }

  build() {
    Column({ space: 14 }) {
      Flex({ direction: this.bp === 'lg' ? FlexDirection.Row : FlexDirection.Column, space: { main: LengthMetrics.vp(12) } }) {
        this.locations()
        Column({ space: 8 }) {
          this.breadcrumb()
          if (this.loadFailed) {
            this.unreachableState()
          } else if (this.entries.length === 0) {
            this.emptyDir()
          } else {
            List({ space: 3, scroller: this.listScroller }) {
              ForEach(this.entries, (entry: FileEntry) => {
                ListItem() {
                  this.entryRow(entry)
                }
              }, (entry: FileEntry): string => this.entryKey(entry))
            }
            .width('100%')
            .layoutWeight(1)
            .borderRadius(11)
            .border({ width: 1, color: $r('app.color.divider') })
            .backgroundColor($r('app.color.card_background'))
            .clip(true)
          }
        }
        .width(this.bp === 'lg' ? 0 : '100%')
        .height(this.bp === 'lg' ? '100%' : 0)
        .layoutWeight(1)
      }
      .width('100%')
      .layoutWeight(1)
    }
    .width('100%')
    .height('100%')
    .alignItems(HorizontalAlign.Start)
    .padding({ left: 16, right: 16, top: 18, bottom: 14 })
  }
}
