// Add-on install state for the Settings page. The guest writes one batch
// script per add-on into drive C at session start; each script runs msiexec
// and leaves an .ok or .failed marker beside itself. The host only reads
// those files.
import { common } from '@kit.AbilityKit';
import { fileIo } from '@kit.CoreFileKit';

export enum AddonKind { Mono, Gecko }

export interface AddonFiles {
  script: string;
  ok: string;
  failed: string;
}

const MONO_FILES: AddonFiles = {
  script: 'ProgramData/WineTong/addons/install-mono.bat',
  ok: 'ProgramData/WineTong/addons/mono.ok',
  failed: 'ProgramData/WineTong/addons/mono.failed'
};
const GECKO_FILES: AddonFiles = {
  script: 'ProgramData/WineTong/addons/install-gecko.bat',
  ok: 'ProgramData/WineTong/addons/gecko.ok',
  failed: 'ProgramData/WineTong/addons/gecko.failed'
};
// A prefix created by an older media already carries the Mono runtime but has
// no marker; the directory is the fallback for that upgrade path.
const MONO_INSTALLED_DIR: string = 'windows/mono/mono-2.0';

export function addonFiles(kind: AddonKind): AddonFiles {
  return kind === AddonKind.Mono ? MONO_FILES : GECKO_FILES;
}

function addonPath(context: common.Context, relative: string): string {
  return context.filesDir + '/drive_c/' + relative;
}

function exists(path: string): boolean {
  try {
    return fileIo.accessSync(path);
  } catch (_) {
    return false;
  }
}

export function addonScriptAvailable(context: common.Context, kind: AddonKind): boolean {
  return exists(addonPath(context, addonFiles(kind).script));
}

export function addonInstalled(context: common.Context, kind: AddonKind): boolean {
  const files = addonFiles(kind);
  if (exists(addonPath(context, files.ok))) return true;
  // A failed run wins over a partial tree left by an interrupted install.
  if (exists(addonPath(context, files.failed))) return false;
  return kind === AddonKind.Mono && exists(addonPath(context, MONO_INSTALLED_DIR));
}

export function addonFailed(context: common.Context, kind: AddonKind): boolean {
  return exists(addonPath(context, addonFiles(kind).failed));
}

// Removes both result markers before a new run, so a stale marker cannot
// settle the row for the install in flight.
export function clearAddonResult(context: common.Context, kind: AddonKind): void {
  const files = addonFiles(kind);
  for (const relative of [files.ok, files.failed]) {
    const path = addonPath(context, relative);
    try {
      if (fileIo.accessSync(path)) fileIo.unlinkSync(path);
    } catch (_) {
    }
  }
}
