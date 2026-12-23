// Pure planning rules for WineTong's folder import (Task M2-1): the name
// rule one file import applies, plus the depth/length caps, destination
// joins and temp-file naming the recursive copy needs. The module imports
// nothing on purpose: tests/folder-import-plan-test.mjs transpiles this
// exact source on the build host and asserts on it, so the shipped rules
// and the checked rules cannot drift. Everything with I/O or kit
// dependencies stays in FileModel.ets.
//
// The temp-file suffix lives here (not in FileModel) because it is shared
// by three rules at once: FileModel's directory listings hide it, the
// import copy publishes under it, and the plan below rejects source names
// that would collide with it.

// Hidden temp name the import copy publishes through (see importTempPath).
export const IMPORT_TEMP_SUFFIX: string = '.winetong-import.part';

// Deepest imported path: relPath may span up to 32 components below the
// picked folder. Deeper subtrees are reported as skipped rows instead of
// being walked, which also bounds symlink cycles and pathological trees.
export const FOLDER_IMPORT_MAX_DEPTH: number = 32;

// Longest imported relPath in characters. 1024 keeps every derived path
// (source uri, temp file, destination) far below the OS PATH_MAX even when
// destRoot is a long granted alias; longer entries are skipped rows.
export const FOLDER_IMPORT_MAX_REL_PATH: number = 1024;

// The one name rule file import applies, shared by picked files and by
// every folder entry: a real, single path component. Mirrors the guest
// path check's rejection set (no '..' component, no separators).
export function isValidImportName(name: string): boolean {
  if (name.length === 0 || name === '.' || name === '..') {
    return false;
  }
  return !name.includes('/') && !name.includes('\\');
}

// Number of components in a walk relPath: children of the picked folder
// have depth 1, their children 2, and so on. Pure.
export function folderRelDepth(relPath: string): number {
  return relPath.split('/').length;
}

// Why the plan rejects an entry before any I/O; null = the entry is
// importable. Checked in this order, first match wins: the name rule
// (basename must be a real component), the reserved temp suffix (a source
// file under that name would be imported invisible to this app's own
// listings, so it is reported skipped instead), then the depth and length
// caps. The returned values are log labels, not user text.
export type FolderEntryRejection = 'name' | 'temp-name' | 'depth' | 'length';

export function folderEntryRejection(relPath: string): FolderEntryRejection | null {
  const slash: number = relPath.lastIndexOf('/');
  const name: string = slash < 0 ? relPath : relPath.substring(slash + 1);
  if (!isValidImportName(name)) {
    return 'name';
  }
  if (name.endsWith(IMPORT_TEMP_SUFFIX)) {
    return 'temp-name';
  }
  if (folderRelDepth(relPath) > FOLDER_IMPORT_MAX_DEPTH) {
    return 'depth';
  }
  if (relPath.length > FOLDER_IMPORT_MAX_REL_PATH) {
    return 'length';
  }
  return null;
}

// Destination path of the picked folder (relPath '') or of one walked entry
// under it. destRoot may carry trailing slashes; they are stripped so the
// join never doubles them. Names with spaces and non-ASCII characters pass
// through unchanged — path joining is string work only. Pure.
export function joinFolderDest(destRoot: string, folderName: string, relPath: string): string {
  const base: string = destRoot.replace(/\/+$/, '');
  if (relPath.length === 0) {
    return base + '/' + folderName;
  }
  return base + '/' + folderName + '/' + relPath;
}

// Hidden temp path the import copy writes before publishing to destPath's
// final name (same directory, so the rename stays on one filesystem). Pure.
export function importTempPath(destDir: string, name: string): string {
  return destDir + '/.' + name + IMPORT_TEMP_SUFFIX;
}
