// File browsing model for WineTong's C/Z drives. All operations go through
// fileIo, which routes both channels through the file-access framework:
// C uses the sandbox path (filesDir/drive_c) and Z uses the granted download
// alias path (the form persisted as z_uri). The raw syscall view of this
// process has no mount for the Z alias — never hand these paths to the
// in-process worker; it takes the granted directory fd instead.
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { splitRelativeComponents } from './AppLibraryStore';
import {
  IMPORT_TEMP_SUFFIX, folderEntryRejection, importTempPath, isValidImportName, joinFolderDest
} from './FolderImportPlan';

const DOMAIN: number = 0;
const TAG: string = 'WineTongFiles';
const COPY_CHUNK_BYTES: number = 4 * 1024 * 1024;
// DocumentSelectOptions caps multi-select at 9 (documented range).
const PICKER_MAX_SELECT: number = 9;

export interface FileEntry {
  name: string;
  isDir: boolean;
  size: number;
  // Seconds since the epoch, as reported by fileIo.statSync.
  mtime: number;
}

// States an import row can end in. Both the file import and the folder
// import below report through ImportItemResult with it.
export type ImportItemState = 'ok' | 'conflict' | 'skipped';

export interface ImportItemResult {
  name: string;
  uri: string;
  // ok = copied into destRoot; conflict = the final name already exists and
  // was left untouched (collisions are never auto-resolved, the caller
  // decides); skipped = the file could not be read or copied.
  state: ImportItemState;
}

export interface ImportResult {
  total: number;
  items: ImportItemResult[];
}

function joinRelative(root: string, parts: string[]): string {
  const base: string = root.replace(/\/+$/, '');
  if (parts.length === 0) {
    return base;
  }
  return base + '/' + parts.join('/');
}

// True when the path contains a '..' component (the one rule that rejects).
function rejectPath(path: string, what: string): boolean {
  if (splitRelativeComponents(path) === null) {
    hilog.warn(DOMAIN, TAG, 'Rejected %{public}s path with a ".." component: %{public}s', what, path);
    return true;
  }
  return false;
}

// Lists root/rel. Component-wise validation mirrors the runtime semantics:
// every '..' component rejects the whole path. The root itself is passed as
// rel '' (or '/').
// Return contract: null = the channel is inaccessible (an unset root, or the
// list call failed — usually a stale Z grant); the caller decides between a
// re-auth entry and an empty state. [] = the directory was listed and is
// empty. A rejected rel (caller bug) also yields [] with a logged warning.
// The channel probe and re-auth UX live in the device verification tasks,
// not here.
export function listDir(root: string, rel: string): FileEntry[] | null {
  if (root.length === 0) {
    return null;
  }
  if (rejectPath(rel, 'relative')) {
    return [];
  }
  const parts = splitRelativeComponents(rel) as string[];
  const dir: string = joinRelative(root, parts);
  let names: string[];
  try {
    names = fileIo.listFileSync(dir);
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'listFile failed for %{public}s: %{public}s', dir, JSON.stringify(error));
    return null;
  }
  const out: FileEntry[] = [];
  for (const name of names) {
    // In-flight import temp files are an implementation detail of this
    // module (see copyToPath / copyToPathAsync) and never part of a
    // directory listing.
    if (name.endsWith(IMPORT_TEMP_SUFFIX)) {
      continue;
    }
    try {
      const stat = fileIo.statSync(dir + '/' + name);
      out.push({
        name: name,
        isDir: stat.isDirectory(),
        size: stat.size,
        mtime: stat.mtime
      });
    } catch (error) {
      // The entry vanished (or became unreadable) between list and stat;
      // drop it instead of showing a half-known entry.
      hilog.warn(DOMAIN, TAG, 'stat failed for %{public}s/%{public}s: %{public}s',
        dir, name, JSON.stringify(error));
    }
  }
  return out;
}

// Copies srcFd to dstFd through the fd API in 4 MiB chunks, sequential writes.
function copyViaFds(srcFd: number, dstFd: number): void {
  const chunk: ArrayBuffer = new ArrayBuffer(COPY_CHUNK_BYTES);
  let pos: number = 0;
  for (;;) {
    const read: number = fileIo.readSync(srcFd, chunk, { offset: pos });
    if (read <= 0) {
      break;
    }
    fileIo.writeSync(dstFd, chunk, { length: read });
    pos += read;
    if (read < COPY_CHUNK_BYTES) {
      break;
    }
  }
}

function unlinkQuietly(path: string): void {
  try {
    if (fileIo.accessSync(path)) {
      fileIo.unlinkSync(path);
    }
  } catch (_) {
  }
}

function closeQuietly(file: fileIo.File | null): void {
  if (file !== null) {
    try {
      fileIo.closeSync(file);
    } catch (_) {
    }
  }
}

// Copies one source (a picker-granted uri, or any readable path) to
// destPath (the full final path) via a hidden temp file: open(uri
// READ_ONLY) -> write temp -> close -> rename to the final name. The rename
// only happens after a fresh existence check, so a file created under the
// final name during the copy is reported as a conflict instead of being
// clobbered. Shared by the single-file import (below) and the folder walk
// (copyToPathAsync, which keeps this discipline on async I/O).
function copyToPath(uri: string, destPath: string): ImportItemState {
  const slash: number = destPath.lastIndexOf('/');
  const dir: string = slash > 0 ? destPath.substring(0, slash) : '';
  const name: string = slash >= 0 ? destPath.substring(slash + 1) : '';
  if (dir.length === 0 || name.length === 0) {
    return 'skipped';
  }
  const temp: string = importTempPath(dir, name);
  let src: fileIo.File | null = null;
  let dst: fileIo.File | null = null;
  try {
    try {
      if (fileIo.accessSync(destPath)) {
        return 'conflict';
      }
    } catch (_) {
      // An access error falls through to the copy attempt below.
    }
    src = fileIo.openSync(uri, fileIo.OpenMode.READ_ONLY);
    dst = fileIo.openSync(temp,
      fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
    copyViaFds(src.fd, dst.fd);
    // Flush the copy before the rename so a crash cannot leave a truncated
    // file under the final name (same discipline as AppLibraryStore.saveLibrary).
    fileIo.fsyncSync(dst.fd);
    fileIo.closeSync(dst);
    dst = null;
    fileIo.closeSync(src);
    src = null;
    if (fileIo.accessSync(destPath)) {
      unlinkQuietly(temp);
      return 'conflict';
    }
    fileIo.renameSync(temp, destPath);
    return 'ok';
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Import failed for %{public}s: %{public}s', destPath, JSON.stringify(error));
    unlinkQuietly(temp);
    return 'skipped';
  } finally {
    closeQuietly(dst);
    closeQuietly(src);
  }
}

// Copies one picked file into destRoot under its own name. Name validation
// and the copy discipline are the same rule set the folder import applies
// (FolderImportPlan.isValidImportName / copyToPath).
function importOne(uri: string, destRoot: string): ImportItemResult {
  let name: string = '';
  try {
    name = new fileUri.FileUri(uri).name;
  } catch (_) {
    return { name: '', uri: uri, state: 'skipped' };
  }
  if (!isValidImportName(name)) {
    return { name: name, uri: uri, state: 'skipped' };
  }
  const dest: string = joinFolderDest(destRoot, name, '');
  return { name: name, uri: uri, state: copyToPath(uri, dest) };
}

// DocumentViewPicker multi-select into destRoot (the current C/Z directory).
// An empty selection (picker canceled) returns total 0; a null result means
// the picker channel itself failed, which the caller can tell the user apart
// from a cancel (same null-means-unreachable shape as listDir). The destRoot
// is created best-effort; each file that then fails reports skipped.
export async function importFromPicker(context: common.Context, destRoot: string): Promise<ImportResult | null> {
  if (destRoot.length === 0 || rejectPath(destRoot, 'destination')) {
    return { total: 0, items: [] };
  }
  const options = new picker.DocumentSelectOptions();
  options.maxSelectNumber = PICKER_MAX_SELECT;
  let uris: string[] = [];
  try {
    uris = await new picker.DocumentViewPicker(context).select(options);
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Import picker failed: %{public}s', JSON.stringify(error));
    return null;
  }
  const result: ImportResult = { total: uris.length, items: [] };
  if (uris.length === 0) {
    return result;
  }
  try {
    fileIo.mkdirSync(destRoot, true);
  } catch (_) {
  }
  for (const uri of uris) {
    result.items.push(importOne(uri, destRoot));
  }
  return result;
}

// The per-file import primitive behind importFromPicker, for callers that
// already hold one picked uri (the library page's re-locate flow). Same
// contract: ok = copied, conflict = the final name already existed and was
// left untouched, skipped = unreadable/uncopyable.
export function importUri(uri: string, destRoot: string): ImportItemResult {
  return importOne(uri, destRoot);
}

// ---- Folder import -------------------------------------------------------------

// One walked file under the picked folder. relPath is '/'-separated and
// relative to the picked folder (the folder's own name is not part of it);
// the plan rules in FolderImportPlan have already passed it.
interface FolderWalkRow {
  relPath: string;
  // Source uri for copyable rows; '' for rows rejected by the plan rules
  // (they are reported as skipped without any I/O) and for over-cap
  // directory markers (relPath then ends in '/' and stands in for the whole
  // un-walked subtree).
  uri: string;
  copyable: boolean;
}

// Walk stack entry: one pending directory to list.
interface FolderWalkDir {
  uri: string;
  rel: string;
}

export interface FolderImportResult {
  // Display name of the picked folder. '' = nothing was picked (a canceled
  // picker — the caller stays silent, like total 0 on the file import); a
  // non-empty name = a completed run, even when it copied nothing.
  folderName: string;
  // Files planned copyable (directories are structure, not rows).
  total: number;
  items: ImportItemResult[];
  // destRoot/folderName already existed: nothing was copied (no auto-merge,
  // no auto-rename — same policy as per-file conflicts; the caller decides).
  rootConflict: boolean;
}

// Async twin of copyViaFds: the await per 4 MiB chunk keeps the UI event
// loop alive during large copies, so the folder import's progress callback
// actually renders between chunks. Same sequential-chunk discipline.
async function copyViaFdsAsync(srcFd: number, dstFd: number): Promise<void> {
  const chunk: ArrayBuffer = new ArrayBuffer(COPY_CHUNK_BYTES);
  let pos: number = 0;
  for (;;) {
    const read: number = await fileIo.read(srcFd, chunk, { offset: pos });
    if (read <= 0) {
      break;
    }
    let written = await fileIo.write(dstFd, chunk, { length: read });
    if (written <= 0) throw new Error('File write stalled');
    while (written < read) {
      const count = await fileIo.write(dstFd, chunk.slice(written, read));
      if (count <= 0) throw new Error('File write stalled');
      written += count;
    }
    pos += read;
  }
}

// Folder-import twin of copyToPath with async fd I/O; same hidden temp file,
// same fsync before close, same fresh-existence check before the rename and
// the same conflict rule (never overwrite, report and move on).
async function copyToPathAsync(uri: string, destPath: string): Promise<ImportItemState> {
  const slash: number = destPath.lastIndexOf('/');
  const dir: string = slash > 0 ? destPath.substring(0, slash) : '';
  const name: string = slash >= 0 ? destPath.substring(slash + 1) : '';
  if (dir.length === 0 || name.length === 0) {
    return 'skipped';
  }
  const temp: string = importTempPath(dir, name);
  let src: fileIo.File | null = null;
  let dst: fileIo.File | null = null;
  try {
    try {
      if (fileIo.accessSync(destPath)) {
        return 'conflict';
      }
    } catch (_) {
      // An access error falls through to the copy attempt below.
    }
    src = await fileIo.open(uri, fileIo.OpenMode.READ_ONLY);
    dst = await fileIo.open(temp,
      fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
    await copyViaFdsAsync(src.fd, dst.fd);
    fileIo.fsyncSync(dst.fd);
    await fileIo.close(dst);
    dst = null;
    await fileIo.close(src);
    src = null;
    if (fileIo.accessSync(destPath)) {
      unlinkQuietly(temp);
      return 'conflict';
    }
    fileIo.renameSync(temp, destPath);
    return 'ok';
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Folder import failed for %{public}s: %{public}s',
      destPath, JSON.stringify(error));
    unlinkQuietly(temp);
    return 'skipped';
  } finally {
    closeQuietly(dst);
    closeQuietly(src);
  }
}

// DocumentViewPicker folder mode into destRoot: the picked folder is copied
// recursively under its own name (destRoot/<folderName>/...), preserving the
// relative structure. Contract family of importFromPicker: null = the picker
// or the channel failed and the caller should toast (a canceled picker is
// NOT null — it returns folderName ''); a returned result = a completed run,
// with per-file conflicts and skips in items and nothing auto-resolved. The
// walk is iterative with the plan's depth cap, so symlink cycles and
// pathological trees surface as skipped rows instead of a recursion bomb; a
// subdirectory that cannot be listed is logged and its subtree is absent
// from the run. onProgress, when given, reports (files settled, total
// planned) between chunks.
export async function importFolderFromPicker(context: common.Context, destRoot: string,
  onProgress?: (settled: number, total: number) => void): Promise<FolderImportResult | null> {
  if (destRoot.length === 0 || rejectPath(destRoot, 'destination')) {
    return { folderName: '', total: 0, items: [], rootConflict: false };
  }
  const options = new picker.DocumentSelectOptions();
  // Folder mode takes exactly one directory (the picker caps directory
  // selection at one itself; the FOLDER mode is the documented
  // DocumentSelectOptions.selectMode since API 11).
  options.maxSelectNumber = 1;
  options.selectMode = picker.DocumentSelectMode.FOLDER;
  let uris: string[] = [];
  try {
    uris = await new picker.DocumentViewPicker(context).select(options);
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Folder import picker failed: %{public}s', JSON.stringify(error));
    return null;
  }
  const result: FolderImportResult = { folderName: '', total: 0, items: [], rootConflict: false };
  if (uris.length === 0) {
    return result;
  }
  const folderUri: string = uris[0];
  let folderName: string = '';
  try {
    folderName = new fileUri.FileUri(folderUri).name;
  } catch (_) {
  }
  if (!isValidImportName(folderName)) {
    // The picked folder's own name is unreadable — no copyable destination
    // can be planned; report like a picker/channel failure (null = cannot
    // proceed), not like a user cancel.
    hilog.error(DOMAIN, TAG, 'Folder import got an unreadable folder name');
    return null;
  }
  // The root name obeys the same plan rules as every walked entry: a root
  // published under the reserved temp suffix would land in a destination
  // this app's own listings hide forever (the plan's temp-name rule —
  // for a single-component root name, depth and length cannot fire first).
  if (folderEntryRejection(folderName) === 'temp-name') {
    hilog.error(DOMAIN, TAG, 'Folder import rejected a reserved temp-suffix root name');
    return null;
  }
  result.folderName = folderName;
  const destFolder: string = joinFolderDest(destRoot, folderName, '');
  try {
    if (fileIo.accessSync(destFolder)) {
      result.rootConflict = true;
      return result;
    }
  } catch (_) {
    // Absent (or the access check errored) — proceed with the import.
  }

  // Walk phase: breadth-first over listFile, entries flattened into rows in
  // encounter order (rejected entries become non-copyable rows so the
  // summary says what was left out). The root folder failing to list is a
  // channel failure (null); a subdirectory that fails is logged and skipped.
  const rows: FolderWalkRow[] = [];
  const stack: FolderWalkDir[] = [{ uri: folderUri, rel: '' }];
  let head: number = 0;
  while (head < stack.length) {
    const dir: FolderWalkDir = stack[head];
    head += 1;
    let names: string[] = [];
    try {
      names = await fileIo.listFile(dir.uri);
    } catch (error) {
      if (dir.rel.length === 0) {
        hilog.error(DOMAIN, TAG, 'Folder import listFile failed for the picked folder: %{public}s',
          JSON.stringify(error));
        return null;
      }
      hilog.warn(DOMAIN, TAG, 'Folder import listFile failed for %{public}s: %{public}s',
        dir.rel, JSON.stringify(error));
      continue;
    }
    for (const name of names) {
      const rel: string = dir.rel.length === 0 ? name : dir.rel + '/' + name;
      const rejection = folderEntryRejection(rel);
      const childUri: string = dir.uri + '/' + name;
      let isDir: boolean = false;
      let statFailed: boolean = false;
      try {
        isDir = (await fileIo.stat(childUri)).isDirectory();
      } catch (_) {
        statFailed = true;
      }
      if (rejection !== null) {
        // A rejected directory stands in for its whole un-walked subtree;
        // the trailing '/' keeps that visible in the summary rows.
        rows.push({ relPath: isDir ? rel + '/' : rel, uri: '', copyable: false });
        continue;
      }
      if (statFailed) {
        rows.push({ relPath: rel, uri: '', copyable: false });
        continue;
      }
      if (isDir) {
        stack.push({ uri: childUri, rel: rel });
        continue;
      }
      rows.push({ relPath: rel, uri: childUri, copyable: true });
    }
  }

  // Execute phase: create the structure, then copy file rows in walk order
  // through the async fd discipline. The destination folder and every
  // subdirectory are created best-effort; a file whose directory cannot be
  // created reports skipped like any other copy failure.
  for (const row of rows) {
    if (row.copyable) {
      result.total += 1;
    }
  }
  try {
    fileIo.mkdirSync(destFolder, true);
  } catch (_) {
  }
  let settled: number = 0;
  if (onProgress !== undefined && result.total > 0) {
    onProgress(0, result.total);
  }
  for (const row of rows) {
    let state: ImportItemState = 'skipped';
    if (row.copyable) {
      const destPath: string = joinFolderDest(destRoot, folderName, row.relPath);
      const destDir: string = destPath.substring(0, destPath.lastIndexOf('/'));
      try {
        fileIo.mkdirSync(destDir, true);
      } catch (_) {
      }
      state = await copyToPathAsync(row.uri, destPath);
      settled += 1;
      if (onProgress !== undefined) {
        onProgress(settled, result.total);
      }
    }
    result.items.push({ name: row.relPath, uri: row.uri, state: state });
  }
  return result;
}

// Save dialog prefilled with the source file name, then a chunked fd copy of
// the source into the returned uri. Canceled dialog returns false.
export async function exportFile(context: common.Context, absPath: string): Promise<boolean> {
  if (absPath.length === 0 || rejectPath(absPath, 'source')) {
    return false;
  }
  const parts = splitRelativeComponents(absPath) as string[];
  if (parts.length === 0) {
    hilog.warn(DOMAIN, TAG, 'Export source has no file name: %{public}s', absPath);
    return false;
  }
  const options = new picker.DocumentSaveOptions();
  options.newFileNames = [parts[parts.length - 1]];
  let uris: string[] = [];
  try {
    uris = await new picker.DocumentViewPicker(context).save(options);
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Export picker failed: %{public}s', JSON.stringify(error));
    return false;
  }
  if (uris.length === 0) {
    return false;
  }
  let src: fileIo.File | null = null;
  let dst: fileIo.File | null = null;
  try {
    src = fileIo.openSync(absPath, fileIo.OpenMode.READ_ONLY);
    dst = fileIo.openSync(uris[0],
      fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
    copyViaFds(src.fd, dst.fd);
    // Flush before close so the exported copy survives a crash (matches
    // AppLibraryStore.saveLibrary).
    fileIo.fsyncSync(dst.fd);
    return true;
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Export of %{public}s failed: %{public}s', absPath, JSON.stringify(error));
    return false;
  } finally {
    closeQuietly(dst);
    closeQuietly(src);
  }
}

// Renames in place; newName must be a bare file name (no separators, no '..'
// component). Never overwrites an existing target; renaming to the same name
// is a no-op success. Confirmation dialogs live in the UI layer.
export function renameFile(absPath: string, newName: string): boolean {
  if (absPath.length === 0 || rejectPath(absPath, 'source')) {
    return false;
  }
  const trimmed: string = newName.trim();
  const nameParts = splitRelativeComponents(trimmed);
  if (nameParts === null || nameParts.length !== 1) {
    hilog.warn(DOMAIN, TAG, 'Rejected rename name: %{public}s', trimmed);
    return false;
  }
  const slash: number = absPath.lastIndexOf('/');
  if (slash <= 0) {
    return false;
  }
  const target: string = absPath.substring(0, slash + 1) + trimmed;
  if (target === absPath) {
    return true;
  }
  try {
    if (fileIo.accessSync(target)) {
      hilog.warn(DOMAIN, TAG, 'Rename target exists: %{public}s', target);
      return false;
    }
    fileIo.renameSync(absPath, target);
    return true;
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Rename of %{public}s failed: %{public}s', absPath, JSON.stringify(error));
    return false;
  }
}

// Deletes one file, or one directory if (and only if) it is empty — the
// model never recurses; the UI confirms before calling.
export function deleteFile(absPath: string): boolean {
  if (absPath.length === 0 || rejectPath(absPath, 'target')) {
    return false;
  }
  try {
    if (fileIo.lstatSync(absPath).isDirectory()) {
      if (fileIo.listFileSync(absPath).length !== 0) return false;
      fileIo.rmdirSync(absPath);
    } else {
      fileIo.unlinkSync(absPath);
    }
    return true;
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Delete of %{public}s failed: %{public}s', absPath, JSON.stringify(error));
    return false;
  }
}

export interface FileTransfer {
  root: string;
  directory: string;
  name: string;
  cut: boolean;
}

// Validate every descendant component before passing a path to fileIo. The
// root is either the app sandbox or the alias from the system folder grant.
async function transferDirectory(root: string, relative: string): Promise<string> {
  const parts = splitRelativeComponents(relative);
  if (root.length === 0 || parts === null) throw new Error('Invalid drive directory');
  let path = root.replace(/\/+$/, '');
  for (const part of parts) {
    path += '/' + part;
    if (!(await fileIo.lstat(path)).isDirectory()) throw new Error('Directory changed');
  }
  return path;
}

async function transferExists(path: string): Promise<boolean> {
  try {
    await fileIo.lstat(path);
    return true;
  } catch (error) {
    if ((error as BusinessError).code === 13900002) return false;
    throw new Error('Could not inspect destination');
  }
}

export async function createDriveDirectory(root: string, relative: string, name: string): Promise<ImportItemState> {
  if (folderEntryRejection(name) !== null || !isValidImportName(name)) return 'skipped';
  try {
    await fileIo.mkdir((await transferDirectory(root, relative)) + '/' + name);
    return 'ok';
  } catch (error) {
    return (error as BusinessError).code === 13900015 ? 'conflict' : 'skipped';
  }
}

interface TransferSnapshot {
  path: string;
  ino: bigint;
  mtime: number;
  ctime: number;
  mtimeNs?: bigint;
  ctimeNs?: bigint;
  size: number;
}

async function copyTransferTree(source: string, target: string, relative: string,
  snapshots: TransferSnapshot[]): Promise<void> {
  const stat = await fileIo.lstat(source);
  snapshots.push({ path: source, ino: stat.ino, mtime: stat.mtime, ctime: stat.ctime,
    mtimeNs: stat.mtimeNs, ctimeNs: stat.ctimeNs, size: stat.size });
  if (stat.isFile()) {
    if (await copyToPathAsync(source, target) !== 'ok') throw new Error('File copy failed');
    return;
  }
  if (!stat.isDirectory()) throw new Error('Unsupported source entry');
  await fileIo.mkdir(target);
  for (const name of await fileIo.listFile(source)) {
    const child = relative.length === 0 ? name : relative + '/' + name;
    if (!isValidImportName(name) || folderEntryRejection(child) !== null) {
      throw new Error('Unsupported source path');
    }
    await copyTransferTree(source + '/' + name, target + '/' + name, child, snapshots);
  }
}

// A cross-drive cut copies into a private staging directory, publishes only
// a complete tree and leaves the original if it changed during the copy.
// Same-drive cuts use a rename so open file handles and attributes survive.
export async function pasteDriveEntry(clip: FileTransfer, destRoot: string, destDirectory: string):
  Promise<ImportItemState | 'copied'> {
  if (!isValidImportName(clip.name) || folderEntryRejection(clip.name) !== null) return 'skipped';
  let staging = '';
  try {
    const source = (await transferDirectory(clip.root, clip.directory)) + '/' + clip.name;
    const parent = await transferDirectory(destRoot, destDirectory);
    const destination = parent + '/' + clip.name;
    if (source === destination) return clip.cut ? 'ok' : 'conflict';
    if (parent === source || parent.startsWith(source + '/')) return 'skipped';
    if (await transferExists(destination)) return 'conflict';
    const stat = await fileIo.lstat(source);
    if (!stat.isFile() && !stat.isDirectory()) return 'skipped';
    if (clip.cut && clip.root === destRoot) {
      if (stat.isFile()) await fileIo.moveFile(source, destination, 1);
      else await fileIo.rename(source, destination);
      return 'ok';
    }
    const stagingPath = importTempPath(parent, 'transfer-' + Date.now().toString());
    await fileIo.mkdir(stagingPath);
    staging = stagingPath;
    const staged = staging + '/' + clip.name;
    const snapshots: TransferSnapshot[] = [];
    await copyTransferTree(source, staged, '', snapshots);
    if (await transferExists(destination)) return 'conflict';
    if (stat.isFile()) await fileIo.moveFile(staged, destination, 1);
    else await fileIo.rename(staged, destination);
    if (clip.cut) {
      try {
        for (const snapshot of snapshots) {
          const now = await fileIo.lstat(snapshot.path);
          if (now.ino !== snapshot.ino || now.mtime !== snapshot.mtime ||
            now.ctime !== snapshot.ctime || now.size !== snapshot.size ||
            now.mtimeNs !== snapshot.mtimeNs || now.ctimeNs !== snapshot.ctimeNs) return 'copied';
        }
        if (stat.isDirectory()) await fileIo.rmdir(source);
        else await fileIo.unlink(source);
      } catch (_) {
        return 'copied';
      }
    }
    return 'ok';
  } catch (error) {
    hilog.warn(DOMAIN, TAG, 'Paste failed: %{public}s', JSON.stringify(error));
    return (error as BusinessError).code === 13900015 ? 'conflict' : 'skipped';
  } finally {
    if (staging.length > 0) {
      try {
        await fileIo.rmdir(staging);
      } catch (_) {
      }
    }
  }
}
