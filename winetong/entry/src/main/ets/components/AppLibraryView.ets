// Application shortcuts, search, launch and start-menu discovery. File imports live in FilesView.
import { common } from '@kit.AbilityKit';
import { promptAction } from '@kit.ArkUI';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { LibraryEntry, LaunchSettings, copyLibraryEntry, createEntry, loadLibrary, saveLibrary, upsertEntry, removeEntry, toggleFavorite,
  markLaunched, normalizeRelativePath } from '../service/AppLibraryStore';
import { importUri } from '../service/FileModel';
import { resolveDriveFolder, scanPortablePrograms, scanStartMenuDetailed } from '../service/StartMenuScanner';
import { formatWindowsArguments, splitWindowsArguments } from '../service/LnkParser';
import { LaunchSettingsDialog } from './LaunchSettingsDialog';
import { ImagePixelData, extractIcon } from '../service/IconExtractor';
import { SessionController, SessionPhase } from '../service/SessionController';
import { DX_ENGINE_DXVK } from '../service/SettingsStore';
import { Breakpoint } from '../styles/Breakpoint';

const DOMAIN: number = 0;
const TAG: string = 'WineTongLibrary';
// Grid card sizing follows the WineHua reference: one column per ~300vp of
// available width, 1..4 columns.
const GRID_COLUMN_VP: number = 300;
const GRID_MAX_COLUMNS: number = 4;
// Upper bound on the NUMBER of decoded icons held in this view's state —
// a count cap, not a byte budget (the parser's candidate walk can hand
// over images up to its 4096-edge guard, typically 128-256 px). Once the
// cap is reached, further entries keep the default icon; the state only
// shrinks through the remove/relocate evictions below or the component
// going away — a reload does not free it.
const ICON_STATE_LIMIT: number = 256;

// Navigation contract with the files page: a page fills the container's
// filesLocate state before switching nav to 'files'; the files page reads it
// on entry to open that drive and reveal the directory, then clears it. An
// empty relativeDir means the drive root. entryName optionally names the
// library entry behind the locate — the files page highlights and scrolls to
// that row when it is visible in the opened directory.
export interface LocateTarget {
  drive: 'C' | 'Z';
  relativeDir: string;
  entryName?: string;
}

export type LibraryFilter = 'recent' | 'favorite' | 'all' | 'hidden' | 'builtin';

// Wine's own programs, relative to drive C. Only entries whose file exists
// are inserted; the prefix creates them during wineboot.
interface BuiltinTool {
  name: string;
  relativePath: string;
}

const BUILTIN_TOOLS: BuiltinTool[] = [
  { name: '文件管理器', relativePath: 'windows/system32/explorer.exe' },
  { name: '记事本', relativePath: 'windows/system32/notepad.exe' },
  { name: 'Wine 配置', relativePath: 'windows/system32/winecfg.exe' },
  { name: '注册表编辑器', relativePath: 'windows/regedit.exe' },
  { name: '任务管理器', relativePath: 'windows/system32/taskmgr.exe' },
  { name: '控制面板', relativePath: 'windows/system32/control.exe' },
  { name: '浏览器', relativePath: 'windows/system32/iexplore.exe' },
  { name: '扫雷', relativePath: 'windows/system32/winemine.exe' },
  { name: 'winefile', relativePath: 'windows/system32/winefile.exe' }
];

// Windows-style display path: ('C', 'Tools/app.exe') -> 'C:\Tools\app.exe'.
export function displayPath(entry: LibraryEntry): string {
  return entry.drive + ':\\' + entry.relativePath.replace(/\//g, '\\');
}

// Name order over UTF-16 code units; no locale table, deterministic for M1.
function nameCompare(a: LibraryEntry, b: LibraryEntry): number {
  if (a.name < b.name) return -1;
  if (a.name > b.name) return 1;
  return 0;
}

// Newest first, never-launched last; ties fall to the name order.
function recencyCompare(a: LibraryEntry, b: LibraryEntry): number {
  if (a.lastLaunchAt !== b.lastLaunchAt) {
    return b.lastLaunchAt - a.lastLaunchAt;
  }
  return nameCompare(a, b);
}

// Client-side filter + sort over the loaded array (pure, no I/O). A search
// keyword crosses the filters — it matches name and path case-insensitively
// across the whole library, so an entry filed under another filter stays
// findable (the same rule the WineHua reference applies). Filters:
// - recent: entries launched at least once, newest first;
// - favorite: favorites only;
// - all: everything, favorites first.
export function visibleEntries(entries: LibraryEntry[], filter: LibraryFilter,
  search: string): LibraryEntry[] {
  const kw = search.trim().toLowerCase();
  let list: LibraryEntry[] = filter === 'builtin' ?
    entries.filter((entry: LibraryEntry): boolean => entry.builtin && !entry.hidden) :
    entries.filter((entry: LibraryEntry): boolean => entry.hidden === (filter === 'hidden'));
  if (kw.length > 0) {
    list = list.filter((entry: LibraryEntry): boolean =>
      entry.name.toLowerCase().includes(kw) || entry.relativePath.toLowerCase().includes(kw));
  }
  const out = list.slice(0);
  if (kw.length === 0 && filter === 'recent') {
    return out.filter((entry: LibraryEntry): boolean => entry.lastLaunchAt > 0).sort(recencyCompare);
  }
  if (kw.length === 0 && filter === 'favorite') {
    return out.filter((entry: LibraryEntry): boolean => entry.favorite).sort(recencyCompare);
  }
  return out.sort((a: LibraryEntry, b: LibraryEntry): number =>
    a.favorite === b.favorite ? recencyCompare(a, b) : (a.favorite ? -1 : 1));
}

// Entry re-pointed at a new location on its drive: metadata (name, favorite,
// recency, source) is kept and the identity is recomputed from the new path.
// Null when the new path is invalid (e.g. a '..' component).
export function repointedEntry(entry: LibraryEntry, drive: 'C' | 'Z',
  relativePath: string): LibraryEntry | null {
  const rebuilt = createEntry(drive, relativePath, entry.name, entry.source, entry.args, entry.workdir,
    entry.builtin);
  if (rebuilt === null) {
    return null;
  }
  rebuilt.favorite = entry.favorite;
  rebuilt.lastLaunchAt = entry.lastLaunchAt;
  rebuilt.hidden = entry.hidden;
  rebuilt.launchSettings = entry.launchSettings;
  return rebuilt;
}

// Library array after importing one file. A path the library does not track
// yet is upserted as a new entry; a path it already tracks keeps the stored
// entry untouched. Re-importing a vanished file is exactly the recovery flow
// the invalid badge points at — a wholesale replace there would silently
// reset the user's rename, favorite and last-launch record, so the import
// only proves the file's presence and never re-creates the entry (same
// metadata-preserving rule as repointedEntry / applyRelocate).
export function importUpsertEntry(entries: LibraryEntry[], imported: LibraryEntry): LibraryEntry[] {
  const existing = entries.find((candidate: LibraryEntry): boolean => candidate.id === imported.id);
  if (existing === undefined) {
    return upsertEntry(entries, imported);
  }
  // Same target and launch options (the id decides), so the stored entry is
  // already the merged form; re-upsert it to keep the array refresh uniform.
  return upsertEntry(entries, existing);
}

// Directory part of a relative path ('' = the drive root).
function dirOf(relativePath: string): string {
  const idx = relativePath.lastIndexOf('/');
  return idx > 0 ? relativePath.substring(0, idx) : '';
}

interface EntryItemSpec {
  entry: LibraryEntry;
  iconSize: number;
}

interface FilterDef {
  kind: LibraryFilter;
  label: Resource;
}

// Rename dialog: edits the library display name only; the file keeps its
// name on the drive (file rename is the files page's semantics).
@CustomDialog
struct LibraryRenameDialog {
  controller?: CustomDialogController;
  initial: string = '';
  onDone: (name: string) => void = () => {};
  @State private draft: string = '';

  aboutToAppear(): void {
    this.draft = this.initial;
  }

  build() {
    Column({ space: 14 }) {
      Text($r('app.string.library_rename_title'))
        .fontSize(16)
        .fontColor($r('app.color.text_primary'))
      TextInput({ text: this.draft, placeholder: $r('app.string.library_rename_hint') })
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
        Button($r('app.string.library_rename_confirm'))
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
export struct AppLibraryView {
  // nav is the container's navigation target ('library' | 'running' | 'files'
  // | 'settings' | 'about'); the literal-union type lives in the container,
  // the consumer side tracks it as string.
  @Consume nav: string;
  @Consume bp: Breakpoint;
  @Consume desktopActive: boolean;
  @Consume filesLocate: LocateTarget | null;
  // Launch replies and phase flips are driven by the desktop view's 32 ms
  // tick; the watcher turns the structured reply state into this page's
  // outcome.
  @Consume @Watch('onSessionEvent') session: SessionController;
  @State entries: LibraryEntry[] = [];
  @State filter: LibraryFilter = 'all';
  @State search: string = '';
  // Ids whose backing file is missing or unreachable, refreshed around
  // library mutations; validity is derived state, not part of the schema.
  @State invalidIds: string[] = [];
  // Entry awaiting its Launch reply (doubles as the re-entry guard).
  @State launchingId: string = '';
  @State gridCols: string = '1fr 1fr';
  @State scanning: boolean = false;
  @State private launchSettingsRevision: number = 0;
  // Decoded program icons per entry id, filled by the async extractor.
  // Map.set is observed, so an arriving icon re-renders its row; the row
  // key also carries icon presence (see entryKey).
  @State iconMap: Map<string, ImagePixelData> = new Map<string, ImagePixelData>();
  // Entry ids with an extraction in flight — plain guard set, no rendering.
  private iconScheduled: Set<string> = new Set<string>();
  // request_id of this page's in-flight launch; replies for any other id
  // only advance bookkeeping.
  private pendingLaunchRequest: number = -1;
  private seenReplySerial: number = -1;
  private lastSessionPhase: SessionPhase = SessionPhase.Starting;
  private renameController: CustomDialogController | null = null;
  private launchSettingsController: CustomDialogController | null = null;

  aboutToAppear(): void {
    this.entries = loadLibrary(this.hostContext());
    this.seenReplySerial = this.session.launchReplySerial;
    // Start on a filter that has content when the default one is empty — a
    // freshly imported but never-launched library should not open on an
    // empty 最近使用 (the WineHua reference auto-picks the same way).
    if (this.entries.length > 0 && visibleEntries(this.entries, 'recent', '').length === 0) {
      this.filter = 'all';
    }
    this.lastSessionPhase = this.session.phase;
    this.ensureBuiltinTools();
    this.refreshValidity();
    this.scheduleIcons();
  }

  private hostContext(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  // Raw localized text for composing dynamic dialog bodies (file-name lists).
  private text(res: Resource): string {
    return this.hostContext().resourceManager.getStringSync(res);
  }

  private driveRoot(entry: LibraryEntry): string {
    return entry.drive === 'C' ?
      this.session.driveCRoot(this.hostContext()) : this.session.driveZRoot();
  }

  // Fresh file-reachability check for one entry; an empty Z root (no grant
  // yet) counts as unreachable.
  private fileReachable(entry: LibraryEntry): boolean {
    const root = this.driveRoot(entry);
    if (root.length === 0) {
      return false;
    }
    try {
      return fileIo.accessSync(root + '/' + entry.relativePath);
    } catch (_) {
      return false;
    }
  }

  private isInvalid(entry: LibraryEntry): boolean {
    return this.invalidIds.includes(entry.id);
  }

  private refreshValidity(): void {
    const invalid: string[] = [];
    for (const entry of this.entries) {
      if (!this.fileReachable(entry)) {
        invalid.push(entry.id);
      }
    }
    this.invalidIds = invalid;
  }

  private persist(): void {
    if (!saveLibrary(this.hostContext(), this.entries)) {
      promptAction.showToast({ message: $r('app.string.library_save_failed') });
    }
  }

  // Adds Wine's own tools once their files exist. Existing entries on the
  // same path are marked builtin without losing their name, favorite or
  // launch history. Idempotent; persists only when the array changed.
  private ensureBuiltinTools(): void {
    const root = this.session.driveCRoot(this.hostContext());
    if (root.length === 0) {
      return;
    }
    let next = this.entries;
    let changed = false;
    for (const tool of BUILTIN_TOOLS) {
      try {
        if (!fileIo.accessSync(root + '/' + tool.relativePath)) {
          continue;
        }
      } catch (_) {
        continue;
      }
      const candidate = createEntry('C', tool.relativePath, tool.name, 'import', [], '', true);
      if (candidate === null) {
        continue;
      }
      const existing = next.find((entry: LibraryEntry): boolean => entry.id === candidate.id);
      if (existing === undefined) {
        next = upsertEntry(next, candidate);
        changed = true;
      } else if (!existing.builtin) {
        const marked = copyLibraryEntry(existing);
        marked.builtin = true;
        next = upsertEntry(next, marked);
        changed = true;
      }
    }
    if (changed) {
      this.entries = next;
      this.persist();
    }
  }

  // -- Launch ----------------------------------------------------------------

  private launchEntry(entry: LibraryEntry, options: LaunchSettings = entry.launchSettings): boolean {
    if (this.launchingId.length > 0) {
      return false;
    }
    if (this.session.phase === SessionPhase.Starting) {
      promptAction.showToast({ message: $r('app.string.library_wine_starting') });
      return false;
    }
    if (this.session.phase !== SessionPhase.Desktop) {
      promptAction.showToast({ message: $r('app.string.library_wine_down') });
      return false;
    }
    if (this.isInvalid(entry) || !this.fileReachable(entry)) {
      this.showInvalidDialog(entry);
      return false;
    }
    // The display name travels with the launch: the running page lists the
    // library's name, not the raw file name.
    const renderer = this.resolveRenderer(entry, options.renderer);
    const requestId = this.session.sendLaunch(entry.relativePath, entry.drive === 'Z', entry.name,
      options.argumentsText === null ? entry.args : splitWindowsArguments(options.argumentsText),
      options.directory === null ? entry.workdir : options.directory, options.windowsVersion,
      renderer);
    if (requestId < 0) {
      promptAction.showToast({ message: $r('app.string.library_launch_err_generic') });
      return false;
    }
    hilog.info(DOMAIN, TAG, 'Launch sent id=%{public}d', requestId);
    this.pendingLaunchRequest = requestId;
    this.launchingId = entry.id;
    return true;
  }

  // Zero leaves the session's renderer in place. Validate explicit overrides
  // against the target's executable and the backends in this media.
  private resolveRenderer(entry: LibraryEntry, requested: number): number {
    return requested !== 0 && this.renderersFor(entry).includes(requested) ? requested : 0;
  }

  // WineD3D acceleration is qualified on AMD64. DXVK has both WoW64 DLL sets.
  private renderersFor(entry: LibraryEntry): number[] {
    const available = this.session.supportedWineRenderers;
    const renderers: number[] = [0];
    const root = this.driveRoot(entry);
    if ((available === 0 && !this.session.supportsDXVK) || root.length === 0) return renderers;
    let file: fileIo.File | null = null;
    try {
      file = fileIo.openSync(root + '/' + entry.relativePath, fileIo.OpenMode.READ_ONLY);
      const header = new ArrayBuffer(64);
      if (fileIo.readSync(file.fd, header, { offset: 0 }) !== header.byteLength) return renderers;
      const dos = new DataView(header);
      const ntOffset = dos.getUint32(60, true);
      if (dos.getUint16(0, true) !== 0x5a4d || ntOffset < 64) return renderers;
      const nt = new ArrayBuffer(26);
      if (fileIo.readSync(file.fd, nt, { offset: ntOffset }) !== nt.byteLength) return renderers;
      const coff = new DataView(nt);
      if (coff.getUint32(0, true) !== 0x4550) return renderers;
      const machine = coff.getUint16(4, true);
      const magic = coff.getUint16(24, true);
      const amd64 = machine === 0x8664 && magic === 0x20b;
      const i386 = machine === 0x14c && magic === 0x10b;
      if (amd64 && available >= 1) renderers.push(1);
      if (amd64 && available >= 2) renderers.push(2);
      if ((amd64 || i386) && this.session.supportsDXVK) renderers.push(3);
      return renderers;
    } catch (_) {
      return [0];
    } finally {
      if (file !== null) fileIo.closeSync(file);
    }
  }

  private openLaunchSettings(entry: LibraryEntry, temporary: boolean): void {
    const settings = entry.launchSettings;
    const relative = settings.directory ?? entry.workdir;
    const directory = relative === '' ? '' : entry.drive + ':\\' +
      (relative === '.' ? '' : relative.replace(/\//g, '\\'));
    this.launchSettingsController = new CustomDialogController({
      builder: LaunchSettingsDialog({ entryName: entry.name, drive: entry.drive, temporary: temporary,
        initialArguments: settings.argumentsText ?? formatWindowsArguments(entry.args),
        initialDirectory: directory, initialVersion: settings.windowsVersion,
        initialRenderer: settings.renderer, renderers: this.renderersFor(entry),
        onApply: (draft: LaunchSettings): Promise<boolean> => this.applyLaunchSettings(entry, draft, temporary) }),
      autoCancel: true
    });
    this.launchSettingsController.open();
  }

  private async applyLaunchSettings(entry: LibraryEntry, draft: LaunchSettings, temporary: boolean): Promise<boolean> {
    const dirText = draft.directory?.trim() ?? '';
    const dir = dirText.length === 0 ? '' : await resolveDriveFolder(this.driveRoot(entry), entry.drive, dirText);
    if (dir === null) {
      promptAction.showToast({ message: $r('app.string.launch_directory_invalid') });
      return false;
    }
    const updated: LaunchSettings = {
      argumentsText: draft.argumentsText, directory: dir, windowsVersion: draft.windowsVersion,
      renderer: draft.renderer
    };
    if (temporary) return this.launchEntry(entry, updated);
    const exe = entry.relativePath.substring(entry.relativePath.lastIndexOf('/') + 1).toLowerCase();
    const updatedEntries = this.entries.map((current: LibraryEntry): LibraryEntry => {
      if (current.id !== entry.id && current.relativePath.substring(current.relativePath.lastIndexOf('/') + 1)
        .toLowerCase() !== exe) return current;
      const next = copyLibraryEntry(current);
      next.launchSettings = current.id === entry.id ? updated : {
        argumentsText: current.launchSettings.argumentsText, directory: current.launchSettings.directory,
        windowsVersion: updated.windowsVersion, renderer: current.launchSettings.renderer
      };
      return next;
    });
    if (!saveLibrary(this.hostContext(), updatedEntries)) {
      promptAction.showToast({ message: $r('app.string.library_save_failed') });
      return false;
    }
    this.entries = updatedEntries;
    this.launchSettingsRevision += 1;
    return true;
  }

  private onSessionEvent(): void {
    const phase = this.session.phase;
    if (phase === SessionPhase.Desktop && this.lastSessionPhase !== SessionPhase.Desktop) {
      // An engine reset deletes the library file and drive_c; reload from
      // disk on the next Desktop transition so stale entries never get
      // written back.
      this.entries = loadLibrary(this.hostContext());
      this.iconMap = new Map<string, ImagePixelData>();
      this.iconScheduled.clear();
      this.ensureBuiltinTools();
      this.refreshValidity();
      this.scheduleIcons();
    }
    this.lastSessionPhase = phase;
    if (this.session.launchReplySerial !== this.seenReplySerial) {
      this.seenReplySerial = this.session.launchReplySerial;
      this.settleLaunchReply();
    }
    if (this.launchingId.length > 0 && this.session.phase !== SessionPhase.Desktop) {
      // The session went down before the guest answered; the reply can never
      // arrive, so stop the waiting state instead of a stuck loading entry.
      this.launchingId = '';
      this.pendingLaunchRequest = -1;
      promptAction.showToast({ message: $r('app.string.library_launch_err_generic') });
    }
  }

  private settleLaunchReply(): void {
    if (this.launchingId.length === 0 || this.session.launchReplyId !== this.pendingLaunchRequest) {
      return;
    }
    const launchedId = this.launchingId;
    const requestId = this.pendingLaunchRequest;
    this.launchingId = '';
    this.pendingLaunchRequest = -1;
    if (!this.session.launchAccepted) {
      hilog.warn(DOMAIN, TAG, 'Launch rejected id=%{public}d kind=%{public}s', requestId,
        this.session.launchErrorKind);
      this.showLaunchError(this.session.launchErrorKind);
      return;
    }
    hilog.info(DOMAIN, TAG, 'Launch accepted id=%{public}d', requestId);
    this.entries = markLaunched(this.entries, launchedId, Date.now());
    this.persist();
    // Accepted: reveal the desktop branch; the desktop view's tick forces
    // one full frame and takes the focus back.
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

  // -- Invalid entries -------------------------------------------------------

  private showInvalidDialog(entry: LibraryEntry): void {
    AlertDialog.show({
      title: $r('app.string.library_invalid_title'),
      message: $r('app.string.library_invalid_message', displayPath(entry)),
      primaryButton: {
        value: $r('app.string.library_menu_relocate'),
        action: () => {
          this.relocate(entry);
        }
      },
      secondaryButton: {
        value: $r('app.string.dialog_ok'),
        action: () => {}
      }
    });
  }

  // 重新定位: single-file pick. A file already living on the entry's drive is
  // re-pointed in place (name and favorite stay); a file from outside the
  // drive is copied into the drive root first (the same primitive the import
  // button uses), and a conflict there means the file already exists under
  // its own name — the entry just re-points at it.
  private async relocate(entry: LibraryEntry): Promise<void> {
    const options = new picker.DocumentSelectOptions();
    options.maxSelectNumber = 1;
    let uris: string[] = [];
    try {
      uris = await new picker.DocumentViewPicker(this.hostContext()).select(options);
    } catch (error) {
      hilog.error(DOMAIN, TAG, 'Relocate picker failed: %{public}s', JSON.stringify(error));
      promptAction.showToast({ message: $r('app.string.library_relocate_failed') });
      return;
    }
    if (uris.length === 0) {
      return;
    }
    const root = this.driveRoot(entry);
    if (root.length === 0) {
      promptAction.showToast({ message: $r('app.string.library_relocate_no_z') });
      return;
    }
    let pickedPath: string = '';
    try {
      pickedPath = new fileUri.FileUri(uris[0]).path;
    } catch (_) {
    }
    if (pickedPath.startsWith(root + '/')) {
      const relativePath = normalizeRelativePath(pickedPath.substring(root.length + 1));
      if (relativePath.length > 0 && this.applyRelocate(entry, relativePath)) {
        return;
      }
    }
    const result = importUri(uris[0], root);
    if ((result.state === 'ok' || result.state === 'conflict') &&
      this.applyRelocate(entry, result.name)) {
      return;
    }
    promptAction.showToast({ message: $r('app.string.library_relocate_failed') });
  }

  // Swaps the entry for its re-pointed version. The old identity is removed
  // first so a re-point onto a path that already has an entry cannot
  // duplicate it — the surviving entry keeps its own metadata.
  private applyRelocate(entry: LibraryEntry, relativePath: string): boolean {
    const next = repointedEntry(entry, entry.drive, relativePath);
    if (next === null) {
      return false;
    }
    let updated: LibraryEntry[] = removeEntry(this.entries, entry.id);
    if (!updated.some((candidate: LibraryEntry): boolean => candidate.id === next.id)) {
      updated = upsertEntry(updated, next);
    }
    this.entries = updated;
    this.persist();
    this.refreshValidity();
    // The entry identity changed with the path: drop the old icon state so
    // the new location requests its own (the extractor keys by file
    // identity, and the old icon no longer belongs to this entry).
    this.iconMap.delete(entry.id);
    this.iconScheduled.delete(entry.id);
    this.scheduleIcons();
    hilog.info(DOMAIN, TAG, 'Relocated entry %{public}s -> %{public}s', displayPath(entry), displayPath(next));
    promptAction.showToast({ message: $r('app.string.library_relocate_done') });
    return true;
  }

  // -- Import ----------------------------------------------------------------

  // -- Start-menu scan -------------------------------------------------------

  // The user confirms new shortcut entries before they enter the library.
  private async scanLibrary(portable: boolean): Promise<void> {
    if (this.scanning) {
      return;
    }
    this.scanning = true;
    try {
      const zRoot = this.session.driveZRoot();
      if (portable && zRoot.length === 0) {
        promptAction.showToast({ message: $r('app.string.download_unauthorized') });
        return;
      }
      const knownIds = new Set<string>(this.entries.map((entry: LibraryEntry): string => entry.id));
      const result = portable ? await scanPortablePrograms(zRoot, knownIds) :
        await scanStartMenuDetailed(this.session.driveCRoot(this.hostContext()), zRoot);
      const fresh = result.candidates.filter((entry: LibraryEntry): boolean => !knownIds.has(entry.id));
      if (fresh.length === 0) {
        const none = this.text($r('app.string.library_scan_none'));
        const skipped = result.failed > 0 ? '\n' +
          this.text($r('app.string.library_scan_skipped_prefix')) + result.failed : '';
        promptAction.showToast({ message: none + skipped });
        return;
      }
      this.showScanConfirm(fresh, result.failed);
    } finally {
      this.scanning = false;
    }
  }

  // The confirmation dialog: name and target of every candidate, plus the
  // skipped count when shortcuts could not be parsed/resolved. Confirming
  // applies the whole fresh list; canceling leaves the library untouched.
  private showScanConfirm(fresh: LibraryEntry[], failed: number): void {
    const lines: string[] = [];
    for (const candidate of fresh) {
      lines.push(candidate.name);
      lines.push('  ' + displayPath(candidate));
    }
    if (failed > 0) {
      lines.push(this.text($r('app.string.library_scan_skipped_prefix')) + failed);
    }
    AlertDialog.show({
      title: $r('app.string.library_scan_title'),
      message: lines.join('\n'),
      primaryButton: {
        value: $r('app.string.dialog_cancel'),
        action: () => {}
      },
      secondaryButton: {
        value: $r('app.string.library_scan_confirm'),
        action: () => {
          this.applyScanResult(fresh);
        }
      }
    });
  }

  // Recheck existing IDs when applying a confirmed scan so any entries
  // added while the dialog was open keep their stored metadata.
  private applyScanResult(fresh: LibraryEntry[]): void {
    let added: number = 0;
    for (const entry of fresh) {
      const before: number = this.entries.length;
      this.entries = importUpsertEntry(this.entries, entry);
      if (this.entries.length !== before) {
        added += 1;
      }
    }
    hilog.info(DOMAIN, TAG, 'Scan applied total=%{public}d added=%{public}d', fresh.length, added);
    if (added > 0) {
      this.persist();
      promptAction.showToast({ message: $r('app.string.library_scan_done', added) });
    } else {
      // Every candidate already had its entry by the time of the confirm
      // (an import ran between scan and confirm) — nothing to add.
      promptAction.showToast({ message: $r('app.string.library_scan_none') });
    }
    this.refreshValidity();
    this.scheduleIcons();
  }

  // -- Entry menu ------------------------------------------------------------

  private openRename(entry: LibraryEntry): void {
    this.renameController = new CustomDialogController({
      builder: LibraryRenameDialog({
        initial: entry.name,
        onDone: (name: string) => {
          this.applyRename(entry, name);
        }
      }),
      autoCancel: true
    });
    this.renameController.open();
  }

  private applyRename(entry: LibraryEntry, name: string): void {
    const trimmed = name.trim();
    if (trimmed.length === 0) {
      promptAction.showToast({ message: $r('app.string.library_rename_empty') });
      return;
    }
    const next = copyLibraryEntry(entry);
    next.name = trimmed;
    this.entries = upsertEntry(this.entries, next);
    this.persist();
  }

  // 打开所在目录: hand the directory (and the entry to reveal) to the files
  // page through the container's locate state, then switch the nav target.
  private openLocation(entry: LibraryEntry): void {
    this.filesLocate = { drive: entry.drive, relativeDir: dirOf(entry.relativePath),
      entryName: entry.relativePath.substring(entry.relativePath.lastIndexOf('/') + 1) };
    this.nav = 'files';
  }

  private confirmRemove(entry: LibraryEntry): void {
    AlertDialog.show({
      title: $r('app.string.library_remove_title'),
      message: $r('app.string.library_remove_message', entry.name),
      primaryButton: {
        value: $r('app.string.dialog_cancel'),
        action: () => {}
      },
      secondaryButton: {
        value: $r('app.string.library_menu_remove'),
        fontColor: $r('app.color.danger'),
        action: () => {
          this.entries = removeEntry(this.entries, entry.id);
          this.persist();
          this.refreshValidity();
          // The removed entry's decoded icon is display state keyed by the
          // entry id; re-adding the same file later must re-request (and
          // the extractor re-keys by the file's current size/mtime).
          this.iconMap.delete(entry.id);
          this.iconScheduled.delete(entry.id);
        }
      }
    });
  }

  @Builder
  entryMenu(entry: LibraryEntry) {
    Menu() {
      MenuItem({ content: $r('app.string.library_menu_launch') })
        .onClick(() => {
          this.launchEntry(entry);
        })
      MenuItem({ content: $r('app.string.launch_once') })
        .onClick(() => { this.openLaunchSettings(entry, true); })
      MenuItem({ content: $r('app.string.launch_settings') })
        .onClick(() => { this.openLaunchSettings(entry, false); })
      if (!entry.builtin) {
        MenuItem({ content: entry.hidden ? $r('app.string.library_unhide') : $r('app.string.library_hide') })
          .onClick(() => {
            const next = copyLibraryEntry(entry);
            next.hidden = !entry.hidden;
            this.entries = upsertEntry(this.entries, next);
            this.persist();
            if (!this.entries.some((item: LibraryEntry): boolean => item.hidden)) this.filter = 'all';
          })
      }
      MenuItem({ content: entry.favorite ?
        $r('app.string.library_menu_unfavorite') : $r('app.string.library_menu_favorite') })
        .onClick(() => {
          this.entries = toggleFavorite(this.entries, entry.id);
          this.persist();
        })
      MenuItem({ content: $r('app.string.library_menu_rename') })
        .onClick(() => {
          this.openRename(entry);
        })
      MenuItem({ content: $r('app.string.library_menu_open_dir') })
        .onClick(() => {
          this.openLocation(entry);
        })
      if (this.isInvalid(entry)) {
        MenuItem({ content: $r('app.string.library_menu_relocate') })
          .onClick(() => {
            this.relocate(entry);
          })
      }
      if (!entry.builtin) {
        MenuItem({ content: $r('app.string.library_menu_remove') })
          .contentFontColor($r('app.color.danger'))
          .onClick(() => {
            this.confirmRemove(entry);
          })
      }
    }
  }

  // -- Entry rendering ---------------------------------------------------------

  // Program icon extraction (Task M2-3): after the entry array changes,
  // request icons for every entry that does not have one yet. Extraction is
  // async and on demand — the row builder never parses synchronously; it
  // renders the default glyph until the decoded icon lands in iconMap
  // (Map.set is observed) and its ForEach key changes. The extractor
  // dedupes per path (cache key + in-flight map); this set guards the
  // scheduling side so repeated loads do not stack requests. Rename,
  // favorite and launch-recording flows keep the same entry id (same file),
  // so only the flows that introduce entries schedule here.
  private scheduleIcons(): void {
    for (const entry of this.entries) {
      if (this.iconMap.has(entry.id) || this.iconScheduled.has(entry.id)) {
        continue;
      }
      if (this.iconMap.size + this.iconScheduled.size >= ICON_STATE_LIMIT) {
        return; // bounded icon state; the rest keep the default icon
      }
      const root = this.driveRoot(entry);
      if (root.length === 0) {
        continue; // Z root not granted; re-requested on the next reload
      }
      this.iconScheduled.add(entry.id);
      extractIcon(this.hostContext(), root + '/' + entry.relativePath)
        .then((icon: ImagePixelData | null) => {
          this.iconScheduled.delete(entry.id);
          if (icon !== null) {
            this.iconMap.set(entry.id, icon);
          }
        })
        .catch((_error: Error) => {
          // extractIcon never rejects; this only keeps a framework error
          // from surfacing as an unhandled rejection.
          this.iconScheduled.delete(entry.id);
        });
    }
  }

  // Shared entry content (grid card and list row): extracted icon (or the
  // default glyph until extraction succeeds), the loading spinner while its
  // launch waits for the reply, name, badges and the Windows-style path.
  @Builder
  entryItem($$: EntryItemSpec) {
    Row({ space: 12 }) {
      Stack() {
        if (this.launchingId === $$.entry.id) {
          LoadingProgress().width(22).height(22).color($r('app.color.accent'))
        } else if (this.iconMap.has($$.entry.id)) {
          Image((this.iconMap.get($$.entry.id) as ImagePixelData).pixelMap)
            .width($$.iconSize - 8)
            .height($$.iconSize - 8)
            .objectFit(ImageFit.Contain)
            .draggable(false)
        } else {
          SymbolGlyph($r('sys.symbol.square_grid_2x2'))
            .fontSize(20)
            .fontColor([$r('app.color.accent')])
        }
      }
      .width($$.iconSize)
      .height($$.iconSize)
      .borderRadius(10)
      .backgroundColor($r('app.color.selected_background'))
      Column({ space: 4 }) {
        Row({ space: 6 }) {
          Text($$.entry.name)
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
            .layoutWeight(1)
          if ($$.entry.favorite) {
            Text($r('app.string.library_badge_favorite'))
              .fontSize(10)
              .fontColor($r('app.color.accent'))
              .padding({ left: 5, right: 5, top: 1, bottom: 1 })
              .borderRadius(4)
              .border({ width: 1, color: $r('app.color.accent') })
          }
          if (this.isInvalid($$.entry)) {
            Text($r('app.string.library_badge_invalid'))
              .fontSize(10)
              .fontColor($r('app.color.danger'))
              .padding({ left: 5, right: 5, top: 1, bottom: 1 })
              .borderRadius(4)
              .border({ width: 1, color: $r('app.color.danger') })
          }
        }
        .width('100%')
        Text(displayPath($$.entry))
          .fontSize(11)
          .fontColor($r('app.color.text_secondary'))
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
          // Paths are space-free runs; word-by-word truncation would swallow
          // everything after the drive letter, so break by character.
          .wordBreak(WordBreak.BREAK_ALL)
          .width('100%')
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)
      SymbolGlyph($r('sys.symbol.play'))
        .fontSize(15)
        .fontColor([$r('app.color.text_secondary')])
    }
    .width('100%')
    .alignItems(VerticalAlign.Center)
  }

  @Builder
  gridCard(entry: LibraryEntry) {
    // The item builder call returns void; the card column is the real node
    // carrying the gestures (same as the WineHua reference).
    Column() {
      this.entryItem({ entry: entry, iconSize: 44 })
    }
    .width('100%')
    .padding(12)
    .constraintSize({ minHeight: 76 })
    .borderRadius(12)
    .backgroundColor($r('app.color.card_background'))
    .border({ width: 1, color: $r('app.color.divider') })
    .hoverEffect(HoverEffect.Highlight)
    .onClick(() => {
      this.launchEntry(entry);
    })
    .bindContextMenu(this.entryMenu(entry), ResponseType.LongPress,
      { modalMode: ModalMode.TARGET_WINDOW })
    .bindContextMenu(this.entryMenu(entry), ResponseType.RightClick,
      { modalMode: ModalMode.TARGET_WINDOW })
  }

  @Builder
  listRow(entry: LibraryEntry) {
    Row() {
      this.entryItem({ entry: entry, iconSize: 36 })
    }
    .width('100%')
    .height(62)
    .padding({ left: 14, right: 14 })
    .borderRadius(10)
    .backgroundColor($r('app.color.card_background'))
    .border({ width: 1, color: $r('app.color.divider') })
    .hoverEffect(HoverEffect.Highlight)
    .onClick(() => {
      this.launchEntry(entry);
    })
    .bindContextMenu(this.entryMenu(entry), ResponseType.LongPress,
      { modalMode: ModalMode.TARGET_WINDOW })
    .bindContextMenu(this.entryMenu(entry), ResponseType.RightClick,
      { modalMode: ModalMode.TARGET_WINDOW })
  }

  private entryKey(entry: LibraryEntry): string {
    // Display fields travel in the ForEach key because LibraryEntry fields
    // are plain object properties: with an unchanged key the framework would
    // reuse the old row and a rename/favorite flip would never re-render
    // (the WineHua reference documents the same rule). Icon presence is a
    // display field too — the row must switch from the default glyph to the
    // decoded icon when the extraction lands.
    return entry.id + '|' + entry.name + '|' + (entry.favorite ? '1' : '0') + '|' +
      (this.isInvalid(entry) ? '1' : '0') + '|' + String(entry.lastLaunchAt) + '|' +
      (this.iconMap.has(entry.id) ? '1' : '0') + '|' + String(entry.hidden) + '|' + String(this.launchSettingsRevision);
  }

  // -- Empty state -------------------------------------------------------------

  private emptyTitle(): Resource {
    if (this.search.trim().length > 0) {
      return $r('app.string.library_empty_search_title');
    }
    if (this.entries.length === 0) {
      return $r('app.string.library_empty_title');
    }
    if (this.filter === 'recent') {
      return $r('app.string.library_empty_recent_title');
    }
    if (this.filter === 'hidden') return $r('app.string.library_hidden_empty');
    if (this.filter === 'builtin') return $r('app.string.library_builtin_empty');
    if (this.filter === 'all') return $r('app.string.library_empty_title');
    return $r('app.string.library_empty_favorite_title');
  }

  @Builder
  emptyState() {
    Column({ space: 10 }) {
      SymbolGlyph($r('sys.symbol.square_grid_2x2'))
        .fontSize(46)
        .fontColor([$r('app.color.text_secondary')])
      Text(this.emptyTitle())
        .fontSize(16)
        .fontColor($r('app.color.text_primary'))
      if (this.search.trim().length === 0 && this.entries.length === 0) {
        Text($r('app.string.library_empty_desc'))
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .textAlign(TextAlign.Center)
        Button($r('app.string.library_empty_browse'), { type: ButtonType.Normal })
          .height(44)
          .borderRadius(9)
          .backgroundColor($r('app.color.action_primary'))
          .fontColor($r('app.color.action_text'))
          .onClick(() => {
            this.filesLocate = { drive: 'C', relativeDir: '' };
            this.nav = 'files';
          })
      } else if (this.search.trim().length === 0 && this.filter === 'recent') {
        Text($r('app.string.library_empty_recent_desc'))
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
      } else if (this.search.trim().length === 0 && this.filter === 'favorite') {
        Text($r('app.string.library_empty_favorite_desc'))
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
      }
    }
    .width('100%')
    .layoutWeight(1)
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.Center)
    .padding(24)
  }

  // -- Page ----------------------------------------------------------------------

  private currentEntries(): LibraryEntry[] {
    return visibleEntries(this.entries, this.filter, this.search);
  }

  private filterDefs(): FilterDef[] {
    const filters: FilterDef[] = [
      { kind: 'all', label: $r('app.string.library_filter_all') },
      { kind: 'recent', label: $r('app.string.library_filter_recent') },
      { kind: 'favorite', label: $r('app.string.library_filter_favorite') },
      { kind: 'builtin', label: $r('app.string.library_filter_builtin') }
    ];
    if (this.entries.some((entry: LibraryEntry): boolean => entry.hidden)) {
      filters.push({ kind: 'hidden', label: $r('app.string.library_filter_hidden') });
    }
    return filters;
  }

  @Builder
  scanMenu() {
    Menu() {
      MenuItem({ content: $r('app.string.library_scan_start_menu') }).onClick(() => { this.scanLibrary(false); })
      MenuItem({ content: $r('app.string.library_scan_z') }).onClick(() => { this.scanLibrary(true); })
    }
  }

  build() {
    Column() {
      Row({ space: 8 }) {
        Search({ value: this.search, placeholder: $r('app.string.library_search_hint') })
          .layoutWeight(1)
          .height(44)
          .backgroundColor($r('app.color.card_background'))
          .fontColor($r('app.color.text_primary'))
          .placeholderColor($r('app.color.text_secondary'))
          .onChange((value: string) => { this.search = value; })
        Button($r('app.string.library_scan_menu'), { type: ButtonType.Normal })
          .height(42)
          .fontSize(13)
          .padding({ left: 10, right: 10 })
          .borderRadius(9)
          .backgroundColor($r('app.color.control_background'))
          .fontColor($r('app.color.text_primary'))
          .enabled(!this.scanning)
          .bindMenu(this.scanMenu(), { modalMode: ModalMode.TARGET_WINDOW })
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)
      .padding({ left: 16, right: 16, top: 12, bottom: 5 })

      Row({ space: 8 }) {
        ForEach(this.filterDefs(), (def: FilterDef) => {
          Text(def.label)
            .fontSize(13)
            .fontColor(this.filter === def.kind ?
              $r('app.color.text_primary') : $r('app.color.text_secondary'))
            .backgroundColor(this.filter === def.kind ?
              $r('app.color.selected_background') : Color.Transparent)
            .padding({ left: 12, right: 12 })
            .height(40)
            .borderRadius(8)
            .onClick(() => {
              this.filter = def.kind;
            })
        }, (def: FilterDef): string => def.kind)
      }
      .width('100%')
      .padding({ left: 16, right: 16, top: 5, bottom: 8 })

      if (this.currentEntries().length === 0) {
        this.emptyState()
      } else if (this.bp === 'lg') {
        Grid() {
          ForEach(this.currentEntries(), (entry: LibraryEntry) => {
            GridItem() {
              this.gridCard(entry)
            }
          }, (entry: LibraryEntry): string => this.entryKey(entry))
        }
        .columnsTemplate(this.gridCols)
        .columnsGap(12)
        .rowsGap(12)
        .padding(12)
        .width('100%')
        .layoutWeight(1)
        .onAreaChange((_oldValue: Area, newValue: Area) => {
          const cols = Math.max(1, Math.min(GRID_MAX_COLUMNS,
            Math.floor((newValue.width as number) / GRID_COLUMN_VP)));
          const template = '1fr '.repeat(cols).trim();
          if (template !== this.gridCols) {
            this.gridCols = template;
          }
        })
      } else {
        List({ space: 6 }) {
          ForEach(this.currentEntries(), (entry: LibraryEntry) => {
            ListItem() {
              this.listRow(entry)
            }
          }, (entry: LibraryEntry): string => this.entryKey(entry))
        }
        .width('100%')
        .layoutWeight(1)
        .padding(12)
      }
    }
    .width('100%')
    .height('100%')
    .alignItems(HorizontalAlign.Start)
  }
}
