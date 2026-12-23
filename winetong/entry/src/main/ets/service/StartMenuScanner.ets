// Start-menu scan for WineTong's app library (Task M2-2). HAP-local by the
// architecture rule: the walk and the .lnk reads go through fileIo against
// the sandbox drive_c directly — no guest round-trip, no ctl calls. Scope is
// the standard shortcut locations of a Windows prefix: the all-users start
// menu, every user's roaming start menu, and the public/user desktops,
// walked breadth-first with the folder-import depth discipline.
//
// Each shortcut yields a library entry with its target and optional working
// directory resolved on drive C. The user confirms which scan to import.
import { fileIo } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { parseLink, splitWindowsArguments, windowsPathToDriveRelative } from './LnkParser';
import { createEntry, LibraryEntry } from './AppLibraryStore';

const DOMAIN: number = 0;
const TAG: string = 'WineTongScan';

// Deepest scanned directory below drive_c, in components. Same value and
// rationale as the folder-import cap: it bounds symlink cycles and
// pathological trees; deeper subtrees are simply not walked. The standard
// roots sit five components deep, so the effective shortcut depth under
// them is 27.
export const SCAN_MAX_DEPTH: number = 32;

// Largest .lnk file the scanner reads. Real Shell Link files are a few KiB;
// the cap keeps an oversized or corrupt file from being pulled into memory
// whole (the Wine reference draws the same line at 1 MiB).
export const SCAN_MAX_LNK_BYTES: number = 1024 * 1024;

export interface ScanResult {
  candidates: LibraryEntry[];
  // Shortcuts with unreadable, unsupported or missing targets or working
  // directories. An uninstalled prefix may have no scan roots.
  failed: number;
}

// Walk queue entry: absolute path plus its drive_c-relative spelling (the
// depth measure and the log labels).
interface ScanDir {
  path: string;
  rel: string;
}

const START_MENU_SEGMENTS: string[] =
  ['ProgramData', 'Microsoft', 'Windows', 'Start Menu', 'Programs'];
const USER_MENU_SEGMENTS: string[] =
  ['AppData', 'Roaming', 'Microsoft', 'Windows', 'Start Menu', 'Programs'];
const USERS_DIR: string = 'users';
const PUBLIC_NAME: string = 'Public';
const DESKTOP_NAME: string = 'Desktop';

// True when a parsed target still carries a %...% reference: the expansion
// table did not know the variable, and a path with a literal reference
// cannot name a disk file. (A percent sign without a closing pair — a legal
// file name — passes; only the reference shape rejects.)
function hasEnvReference(value: string): boolean {
  return /%[^%]+%/.test(value);
}

function firstMatchingName(names: string[], wanted: string): string {
  if (names.includes(wanted)) {
    return wanted;
  }
  const lower: string = wanted.toLowerCase();
  for (const name of names) {
    if (name.toLowerCase() === lower) {
      return name;
    }
  }
  return '';
}

// Resolves a segment chain below root case-insensitively, one listFile per
// component. Shortcut paths often spell directories differently from the
// disk (env expansions, installer casing), and drive_c ext4 is
// case-sensitive — the per-segment match mirrors the Wine reference's
// resolveWinPath. Returns the resolved absolute path, '' when a segment is
// missing; when requireFile is set the final entry must be a regular file,
// and the return value is then the drive_c-relative path in the disk's own
// casing.
async function resolveBelow(root: string, segments: string[], requireFile: boolean):
  Promise<string> {
  const base: string = root.replace(/\/+$/, '');
  let cur: string = base;
  for (const segment of segments) {
    let names: string[] = [];
    try {
      names = await fileIo.listFile(cur);
    } catch (_) {
      return '';
    }
    const found: string = firstMatchingName(names, segment);
    if (found.length === 0) {
      return '';
    }
    cur = cur + '/' + found;
  }
  if (!requireFile) {
    return cur;
  }
  try {
    if (!fileIo.statSync(cur).isFile()) {
      return '';
    }
  } catch (_) {
    return '';
  }
  return cur.substring(base.length + 1);
}

// The standard scan roots that exist on this prefix, resolved on disk. A
// missing root (no programs installed yet, no per-user menu) is silently
// absent — the Wine reference treats it the same way.
async function collectScanRoots(base: string): Promise<string[]> {
  const roots: string[] = [];
  const allUsers: string = await resolveBelow(base, START_MENU_SEGMENTS, false);
  if (allUsers.length > 0) {
    roots.push(allUsers);
  }
  const usersDir: string = await resolveBelow(base, [USERS_DIR], false);
  if (usersDir.length > 0) {
    let names: string[] = [];
    try {
      names = await fileIo.listFile(usersDir);
    } catch (_) {
      names = [];
    }
    for (const name of names) {
      const isPublic: boolean = name.toLowerCase() === PUBLIC_NAME.toLowerCase();
      const desktop: string =
        await resolveBelow(base, [USERS_DIR, name, DESKTOP_NAME], false);
      if (desktop.length > 0) {
        roots.push(desktop);
      }
      if (isPublic) {
        continue;
      }
      const segments: string[] = [USERS_DIR, name].concat(USER_MENU_SEGMENTS);
      const menu: string = await resolveBelow(base, segments, false);
      if (menu.length > 0) {
        roots.push(menu);
      }
    }
  }
  return roots;
}

// Iterative breadth-first walk over the resolved roots, collecting .lnk
// files (case-insensitive extension filter) as drive_c-relative paths. The
// depth cap bounds the queue like the folder-import walk; a directory that
// cannot be listed is logged and its subtree is absent from the run.
async function collectLnkFiles(base: string, roots: string[]): Promise<string[]> {
  const queue: ScanDir[] = [];
  for (const root of roots) {
    queue.push({ path: root, rel: root.substring(base.length + 1) });
  }
  const files: string[] = [];
  let head: number = 0;
  while (head < queue.length) {
    const dir: ScanDir = queue[head];
    head += 1;
    let names: string[] = [];
    try {
      names = await fileIo.listFile(dir.path);
    } catch (error) {
      hilog.warn(DOMAIN, TAG, 'Start menu listFile failed for %{public}s: %{public}s',
        dir.rel, JSON.stringify(error));
      continue;
    }
    for (const name of names) {
      const childPath: string = dir.path + '/' + name;
      const childRel: string = dir.rel + '/' + name;
      let isDir: boolean = false;
      try {
        isDir = (await fileIo.stat(childPath)).isDirectory();
      } catch (_) {
        // Vanished (or unreadable) between list and stat — not scannable.
        continue;
      }
      if (isDir) {
        if (childRel.split('/').length > SCAN_MAX_DEPTH) {
          hilog.warn(DOMAIN, TAG, 'Start menu depth cap reached at %{public}s', childRel);
          continue;
        }
        queue.push({ path: childPath, rel: childRel });
      } else if (name.toLowerCase().endsWith('.lnk')) {
        files.push(childRel);
      }
    }
  }
  return files;
}

// Turns one .lnk into a candidate, or reports why it was skipped. Every
// skip reason is logged so a device session can reconstruct the failed
// count from the log.
export async function readShortcutEntry(base: string, lnkRel: string, rootC: string,
  rootZ: string): Promise<LibraryEntry | null> {
  const path: string = base + '/' + lnkRel;
  let size: number = 0;
  try {
    size = fileIo.statSync(path).size;
  } catch (_) {
    hilog.info(DOMAIN, TAG, 'Shortcut stat failed: %{public}s', lnkRel);
    return null;
  }
  if (size <= 0 || size > SCAN_MAX_LNK_BYTES) {
    hilog.info(DOMAIN, TAG, 'Shortcut size out of range (%{public}d): %{public}s', size, lnkRel);
    return null;
  }
  let bytes: ArrayBuffer = new ArrayBuffer(size);
  let file: fileIo.File | null = null;
  try {
    file = await fileIo.open(path, fileIo.OpenMode.READ_ONLY);
    const read: number = await fileIo.read(file.fd, bytes);
    if (read < size) {
      hilog.info(DOMAIN, TAG, 'Shortcut read short (%{public}d of %{public}d): %{public}s',
        read, size, lnkRel);
      return null;
    }
  } catch (error) {
    hilog.info(DOMAIN, TAG, 'Shortcut read failed: %{public}s: %{public}s',
      lnkRel, JSON.stringify(error));
    return null;
  } finally {
    if (file !== null) {
      try {
        await fileIo.close(file);
      } catch (_) {
      }
    }
  }
  const parsed = parseLink(bytes);
  if (parsed === null) {
    hilog.info(DOMAIN, TAG, 'Shortcut unparsable: %{public}s', lnkRel);
    return null;
  }
  const drive: 'C' | 'Z' = parsed.target.trim().toUpperCase().startsWith('Z:') ? 'Z' : 'C';
  const root = (drive === 'C' ? rootC : rootZ).replace(/\/+$/, '');
  const relative = windowsPathToDriveRelative(parsed.target, drive);
  if (relative === null || root.length === 0) {
    hilog.info(DOMAIN, TAG, 'Shortcut target outside available drives (%{public}s): %{public}s',
      parsed.target, lnkRel);
    return null;
  }
  if (hasEnvReference(relative)) {
    hilog.info(DOMAIN, TAG, 'Shortcut target keeps an unexpanded variable: %{public}s', lnkRel);
    return null;
  }
  const resolved: string = await resolveBelow(root, relative.split('/'), true);
  if (resolved.length === 0) {
    hilog.info(DOMAIN, TAG, 'Shortcut target missing on disk (%{public}s): %{public}s',
      relative, lnkRel);
    return null;
  }
  let workdir = '';
  if (parsed.workdir.length > 0) {
    const dir = await resolveDriveFolder(root, drive, parsed.workdir.trim().replace(/^"(.*)"$/, '$1'));
    if (dir === null) {
      hilog.info(DOMAIN, TAG, 'Shortcut working directory missing: %{public}s', lnkRel);
      return null;
    }
    workdir = dir;
  }
  const slash: number = lnkRel.lastIndexOf('/');
  const fileName: string = slash >= 0 ? lnkRel.substring(slash + 1) : lnkRel;
  const name = fileName.substring(0, fileName.length - 4);
  return createEntry(drive, resolved, name, 'located', splitWindowsArguments(parsed.args), workdir);
}

export async function resolveDriveFolder(rootPath: string, drive: 'C' | 'Z', text: string): Promise<string | null> {
  const root = rootPath.replace(/\/+$/, '');
  const dir = windowsPathToDriveRelative(text, drive, true);
  if (root.length === 0 || dir === null || hasEnvReference(dir)) return null;
  const resolved = await resolveBelow(root, dir === '.' ? [] : dir.split('/'), false);
  try {
    if (resolved.length > 0 && (await fileIo.stat(resolved)).isDirectory()) {
      return resolved === root ? '.' : resolved.substring(root.length + 1);
    }
  } catch (_) {
  }
  return null;
}

// Identical launches encountered later (e.g. a desktop copy of a start menu
// shortcut) are ignored. Argument case and boundaries are part of identity.
export async function scanStartMenuDetailed(driveCRoot: string, driveZRoot: string = ''): Promise<ScanResult> {
  const result: ScanResult = { candidates: [], failed: 0 };
  const base: string = driveCRoot.replace(/\/+$/, '');
  if (base.length === 0) {
    return result;
  }
  const roots: string[] = await collectScanRoots(base);
  if (roots.length === 0) {
    return result;
  }
  const files: string[] = await collectLnkFiles(base, roots);
  const seen: Set<string> = new Set<string>();
  for (const lnkRel of files) {
    const candidate = await readShortcutEntry(base, lnkRel, base, driveZRoot);
    if (candidate === null) {
      result.failed += 1;
    } else if (!seen.has(candidate.id)) {
      seen.add(candidate.id);
      result.candidates.push(candidate);
    }
  }
  hilog.info(DOMAIN, TAG, 'Start menu scan done: %{public}d candidate(s), %{public}d skipped',
    result.candidates.length, result.failed);
  return result;
}

export async function scanPortablePrograms(root: string, knownIds: Set<string>): Promise<ScanResult> {
  const result: ScanResult = { candidates: [], failed: 0 };
  const queue: ScanDir[] = [{ path: root, rel: '' }];
  for (let head = 0; head < queue.length && result.candidates.length < 200; head += 1) {
    const dir = queue[head];
    try {
      for (const name of await fileIo.listFile(dir.path)) {
        const path = dir.path + '/' + name;
        const rel = dir.rel === '' ? name : dir.rel + '/' + name;
        const nameIsExe = name.toLowerCase().endsWith('.exe');
        try {
          const stat = await fileIo.lstat(path);
          if (stat.isDirectory() && rel.split('/').length <= 6 && queue.length < 2000) {
            queue.push({ path: path, rel: rel });
          } else if (stat.isFile() && nameIsExe) {
            const entry = createEntry('Z', rel, name.substring(0, name.length - 4), 'import');
            if (entry !== null && !knownIds.has(entry.id)) result.candidates.push(entry);
            if (result.candidates.length === 200) break;
          }
        } catch (_) {
          if (nameIsExe) result.failed += 1;
        }
      }
    } catch (_) {
      result.failed += 1;
    }
  }
  return result;
}
