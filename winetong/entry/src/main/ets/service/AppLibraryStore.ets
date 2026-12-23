// App library persistence for WineTong. Entries reference programs on the
// guest C/Z drives by host-side relative path; the store owns metadata only —
// "remove" drops the entry and never touches the file behind it. The JSON
// file lives in the app sandbox (filesDir/app-library.json); the Wine
// registry and drive letters stay on the guest side.
import { fileIo } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';

const DOMAIN: number = 0;
const TAG: string = 'WineTongLib';
const STORE_FILE: string = 'app-library.json';
const SCHEMA_VERSION: number = 1;

// All fields are written on every save. A load tolerates hand-edited files:
// missing favorite/lastLaunchAt/source or launch options fall back to defaults, entries
// whose path cannot be normalized are dropped, ids are recomputed so they
// stay stable even if the stored id drifted.
export interface LibraryEntry {
  id: string;
  drive: 'C' | 'Z';
  relativePath: string;
  name: string;
  source: 'import' | 'located';
  // Wine's own tools are inserted after the prefix exists. They stay in the
  // library until the prefix no longer provides the file; the UI does not
  // offer hide/remove for them.
  builtin: boolean;
  favorite: boolean;
  lastLaunchAt: number;
  args: string[];
  workdir: string;
  hidden: boolean;
  launchSettings: LaunchSettings;
}

export interface LaunchSettings {
  argumentsText: string | null;
  directory: string | null;
  windowsVersion: number;
  renderer: number;
}

export function sanitizeLaunchSettings(settings: LaunchSettings | undefined): LaunchSettings {
  const version = settings?.windowsVersion ?? 0;
  const renderer = settings?.renderer ?? 0;
  return {
    argumentsText: typeof settings?.argumentsText === 'string' ? settings.argumentsText : null,
    directory: typeof settings?.directory === 'string' ? settings.directory : null,
    windowsVersion: Number.isInteger(version) && version >= 0 && version <= 6 ? version : 0,
    renderer: Number.isInteger(renderer) && renderer >= 0 && renderer <= 3 ? renderer : 0
  };
}

interface LibraryFile {
  schemaVersion: number;
  entries: LibraryEntry[];
}

// Component-wise path normalization, mirroring the runtime/session guest
// path check: split on '/' and '\', drop empty and '.' components, reject the
// whole path when a component equals '..' (a..b.exe stays a valid name).
// Returns null when rejected. FileModel.ets reuses this function so both
// services validate by one rule.
export function splitRelativeComponents(path: string): string[] | null {
  const parts: string[] = path.replace(/\\/g, '/').split('/');
  const out: string[] = [];
  for (const part of parts) {
    if (part === '' || part === '.') {
      continue;
    }
    if (part === '..') {
      return null;
    }
    out.push(part);
  }
  return out;
}

// Normalized slash-joined relative path; '' when the path is rejected or empty.
export function normalizeRelativePath(path: string): string {
  const parts = splitRelativeComponents(path);
  return parts === null ? '' : parts.join('/');
}

// The default identity is lowercased drive letter + '/' + normalized path
// with its case preserved, e.g. ('Z', 'Tools/My App.exe') -> 'z/Tools/My App.exe'.
// The path case stays as written because the guest ext4 is case-sensitive;
// lowercasing it would fold distinct files onto one entry. Spellings that
// differ only in separators ('/' vs '\') or in empty/'.' segments normalize
// onto the same id. Launch options distinguish shortcuts to the same
// executable, and old entries with no options keep their original IDs.
export function createEntry(drive: 'C' | 'Z', relativePath: string, name: string,
  source: 'import' | 'located', args: string[] = [], workdir: string = '',
  builtin: boolean = false): LibraryEntry | null {
  const path = normalizeRelativePath(relativePath);
  const dirParts = splitRelativeComponents(workdir);
  if (path.length === 0 || path.includes('\0') || dirParts === null ||
    workdir.includes('\0') || workdir.includes(':') || /^[\\/]/.test(workdir) ||
    args.some((arg: string): boolean => arg.includes('\0'))) {
    return null;
  }
  const dir = workdir.length === 0 ? '' : (dirParts.join('/') || '.');
  const baseId = drive.toLowerCase() + '/' + path;
  const id = args.length === 0 && dir.length === 0 ?
    baseId : JSON.stringify([baseId, args, dir]);
  const trimmedName = name.trim();
  const fallbackName = path.substring(path.lastIndexOf('/') + 1);
  return {
    id: id,
    drive: drive,
    relativePath: path,
    name: trimmedName.length > 0 ? trimmedName : fallbackName,
    source: source,
    builtin: builtin,
    favorite: false,
    lastLaunchAt: 0,
    args: args.slice(),
    workdir: dir,
    hidden: false,
    launchSettings: sanitizeLaunchSettings(undefined)
  };
}

export function copyLibraryEntry(entry: LibraryEntry): LibraryEntry {
  return {
    id: entry.id, drive: entry.drive, relativePath: entry.relativePath, name: entry.name,
    source: entry.source, builtin: entry.builtin, favorite: entry.favorite,
    lastLaunchAt: entry.lastLaunchAt,
    args: entry.args, workdir: entry.workdir, hidden: entry.hidden,
    launchSettings: entry.launchSettings
  };
}

// Pure array helpers (UI mutates, then saves once):
export function upsertEntry(entries: LibraryEntry[], entry: LibraryEntry): LibraryEntry[] {
  let replaced: boolean = false;
  const out: LibraryEntry[] = [];
  for (const current of entries) {
    if (current.id === entry.id) {
      out.push(entry);
      replaced = true;
    } else {
      out.push(current);
    }
  }
  if (!replaced) {
    out.push(entry);
  }
  return out;
}

export function removeEntry(entries: LibraryEntry[], id: string): LibraryEntry[] {
  return entries.filter((entry: LibraryEntry): boolean => entry.id !== id);
}

export function toggleFavorite(entries: LibraryEntry[], id: string): LibraryEntry[] {
  const entry = entries.find((item: LibraryEntry): boolean => item.id === id);
  if (entry === undefined) return entries;
  const next = copyLibraryEntry(entry);
  next.favorite = !entry.favorite;
  return upsertEntry(entries, next);
}

export function markLaunched(entries: LibraryEntry[], id: string, at: number): LibraryEntry[] {
  const entry = entries.find((item: LibraryEntry): boolean => item.id === id);
  if (entry === undefined) return entries;
  const next = copyLibraryEntry(entry);
  next.lastLaunchAt = at;
  return upsertEntry(entries, next);
}

function storePath(context: common.Context): string {
  return context.filesDir + '/' + STORE_FILE;
}

// Tolerant load: wrong-typed fields fall back to defaults, entries with an
// invalid drive or path are dropped, duplicate ids collapse onto the first.
// A null/non-object element (e.g. JSON "entries": [null]) is dropped here so
// a load never throws.
function sanitizeEntry(raw: LibraryEntry): LibraryEntry | null {
  if (!raw || typeof raw !== 'object') {
    return null;
  }
  const drive: string = raw.drive;
  if (drive !== 'C' && drive !== 'Z') {
    return null;
  }
  const relativePath: string = typeof raw.relativePath === 'string' ? raw.relativePath : '';
  const name: string = typeof raw.name === 'string' ? raw.name : '';
  const args: string[] = Array.isArray(raw.args) &&
    raw.args.every((arg: string): boolean => typeof arg === 'string') ? raw.args : [];
  const workdir: string = typeof raw.workdir === 'string' ? raw.workdir : '';
  const entry = createEntry(drive, relativePath, name, raw.source === 'located' ? 'located' : 'import',
    args, workdir);
  if (entry === null) {
    return null;
  }
  entry.builtin = raw.builtin === true;
  entry.favorite = raw.favorite === true;
  entry.lastLaunchAt = typeof raw.lastLaunchAt === 'number' && raw.lastLaunchAt > 0 ? raw.lastLaunchAt : 0;
  entry.hidden = raw.hidden === true;
  entry.launchSettings = sanitizeLaunchSettings(raw.launchSettings);
  return entry;
}

function sanitizeEntries(raw: LibraryEntry[]): LibraryEntry[] {
  const out: LibraryEntry[] = [];
  for (const candidate of raw) {
    const entry = sanitizeEntry(candidate);
    if (entry === null) {
      continue;
    }
    let duplicate: boolean = false;
    for (const existing of out) {
      if (existing.id === entry.id) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      out.push(entry);
    }
  }
  return out;
}

// Missing file (first run) and unreadable/corrupt content both yield an empty
// library; a load never throws. A schemaVersion other than the current one
// resets to empty: M1 keeps no migration table, so a newer/older file is a
// documented one-time reset rather than silent reuse.
export function loadLibrary(context: common.Context): LibraryEntry[] {
  let text: string;
  try {
    text = fileIo.readTextSync(storePath(context));
  } catch (_) {
    return [];
  }
  let parsed: LibraryFile;
  try {
    parsed = JSON.parse(text) as LibraryFile;
  } catch (error) {
    hilog.warn(DOMAIN, TAG, 'Corrupt library JSON, starting empty: %{public}s', JSON.stringify(error));
    return [];
  }
  if (!parsed || parsed.schemaVersion !== SCHEMA_VERSION || !Array.isArray(parsed.entries)) {
    hilog.warn(DOMAIN, TAG, 'Library schema mismatch (found %{public}s), resetting to empty',
      JSON.stringify(parsed ? parsed.schemaVersion : parsed));
    return [];
  }
  return sanitizeEntries(parsed.entries);
}

// Writes a temp file in the same directory, flushes and closes it, then
// renames over the target. Any failure leaves the previous file untouched,
// removes the temp copy and returns false.
export function saveLibrary(context: common.Context, entries: LibraryEntry[]): boolean {
  const target: string = storePath(context);
  const temp: string = target + '.tmp';
  const document: LibraryFile = {
    schemaVersion: SCHEMA_VERSION,
    entries: entries
  };
  const payload: string = JSON.stringify(document);
  try {
    const file = fileIo.openSync(temp,
      fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
    try {
      fileIo.writeSync(file.fd, payload);
      fileIo.fsyncSync(file.fd);
    } finally {
      fileIo.closeSync(file);
    }
    fileIo.renameSync(temp, target);
    return true;
  } catch (error) {
    hilog.error(DOMAIN, TAG, 'Library save failed: %{public}s', JSON.stringify(error));
    try {
      if (fileIo.accessSync(temp)) {
        fileIo.unlinkSync(temp);
      }
    } catch (_) {
    }
    return false;
  }
}
