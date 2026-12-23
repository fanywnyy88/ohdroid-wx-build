// Download grant for WineTong: the drive Z grant lifecycle — the granted
// directory fd the guest's HostFS mount holds, the z_uri persistence in the
// app settings store, the restore/authorize/re-authorize flows behind them
// and the hostfs roundtrip probe those roots carry. Owned by
// SessionController as one DownloadGrant instance; the controller keeps the
// user-visible flags (downloadUnauthorized, phase) and calls into this unit
// at the same call positions as the statements it replaces.
import { common } from '@kit.AbilityKit';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { preferences } from '@kit.ArkData';
import { hilog } from '@kit.PerformanceAnalysisKit';

const HOSTFS_TEST_DIR: string = '/.winetong-hostfs-probe';

export class DownloadGrant {
  private hostFsC: string = '';
  private hostFsZ: string = '';
  // One-shot token of the hostfs roundtrip probe: non-empty from the probe
  // write until checkHostFs consumed it.
  private hostFsToken: string = '';
  private hostFsZFile: fileIo.File | null = null;
  private settingsStore: preferences.Preferences | null = null;

  // Host-side root of the guest's drive Z for ArkTS-side fileIo access (the
  // same mapping the guest mounts through HostFS; the raw syscall view has
  // no mount for it — see resolveDownloadPath). Empty means no grant yet.
  zRoot(): string {
    return this.hostFsZ;
  }

  // Pass the granted directory FD or -1 for a C-only session.
  downloadFd(): number {
    return this.hostFsZFile?.fd ?? -1;
  }

  // True while a hostfs roundtrip probe is in flight (token not consumed).
  hasPendingRoundtrip(): boolean {
    return this.hostFsToken !== '';
  }

  // Clears an unconsumed probe token (new session attempt).
  resetProbeToken(): void {
    this.hostFsToken = '';
  }

  // Forgets both drive roots after a failed grant (C-only start).
  clearRoots(): void {
    this.hostFsC = '';
    this.hostFsZ = '';
  }

  private resolveDownloadPath(context: common.UIAbilityContext, uri: string): boolean {
    // The DOWNLOAD save silently grants the directory as a docs-domain URI.
    // fileIo routes through the file-access framework, so the granted URI is
    // usable from ArkTS (both the /storage/Users/currentUser alias and the
    // /storage/media/<userId> form answer accessSync), but the raw syscall
    // view of this process has no mount for either form — the acceptance run
    // and the 2026-11-22 probe both saw native open() fail with ENOENT while
    // fileIo succeeded. The in-process worker therefore cannot take a Z path;
    // it takes the directory fd instead: fs.open on the granted URI returns a
    // real kernel directory fd in this process. Pass it to start() as a
    // borrowed descriptor; native launch retains its own copy for HostFS. Keep
    // the path for ArkTS-side fileIo access.
    try {
      this.hostFsZ = new fileUri.FileUri(uri).path.replace(/\/+$/, '');
      if (this.hostFsZFile) {
        fileIo.closeSync(this.hostFsZFile);
        this.hostFsZFile = null;
      }
      this.hostFsZFile = fileIo.openSync(uri, fileIo.OpenMode.READ_ONLY);
      return true;
    } catch (error) {
      hilog.error(0, 'WineTong', 'Download directory open failed %{public}s', JSON.stringify(error));
      return false;
    }
  }

  // Releases ArkTS's handle. The worker closes its own descriptor on exit.
  closeHostFsZFile(): void {
    try {
      if (this.hostFsZFile) {
        fileIo.closeSync(this.hostFsZFile);
      }
    } catch (error) {
      hilog.warn(0, 'WineTong', 'Download fd close failed %{public}s', JSON.stringify(error));
    }
    this.hostFsZFile = null;
  }

  private loadSettings(context: common.UIAbilityContext): preferences.Preferences {
    if (!this.settingsStore) {
      this.settingsStore = preferences.getPreferencesSync(context, { name: 'winetong_settings' });
    }
    return this.settingsStore;
  }

  private persistDownloadUri(context: common.UIAbilityContext, uri: string): void {
    try {
      const store = this.loadSettings(context);
      store.putSync('z_uri', uri);
      store.flush();
    } catch (error) {
      hilog.warn(0, 'WineTong', 'z_uri persist failed %{public}s', JSON.stringify(error));
    }
  }

  restoreDownload(context: common.UIAbilityContext): boolean {
    try {
      const saved = this.loadSettings(context).getSync('z_uri', '') as string;
      if (!saved.startsWith('file://')) return false;
      this.hostFsC = context.filesDir + '/drive_c';
      if (!this.resolveDownloadPath(context, saved)) return false;
      hilog.info(0, 'WineTong', 'DOWNLOAD_RESTORED fd=%{public}d', this.hostFsZFile?.fd ?? -1);
      return true;
    } catch (_) {
    }
    return false;
  }

  async authorizeDownload(context: common.UIAbilityContext): Promise<void> {
    const options = new picker.DocumentSaveOptions();
    options.pickerMode = picker.DocumentPickerMode.DOWNLOAD;
    const uris = await new picker.DocumentViewPicker(context).save(options);
    if (uris.length === 0) throw new Error('Download directory unavailable');
    this.hostFsC = context.filesDir + '/drive_c';
    if (!this.resolveDownloadPath(context, uris[0])) {
      throw new Error('Download directory unavailable');
    }
    hilog.info(0, 'WineTong', 'DOWNLOAD_AUTHORIZED uri=%{public}s fd=%{public}d', uris[0],
      this.hostFsZFile?.fd ?? -1);
    this.persistDownloadUri(context, uris[0]);
  }

  async prepareHostFs(context: common.UIAbilityContext): Promise<void> {
    await this.authorizeDownload(context);
    this.hostFsToken = 'WineTong ' + Date.now().toString();
    for (const root of [this.hostFsC, this.hostFsZ]) {
      const path = root + HOSTFS_TEST_DIR;
      if (!fileIo.accessSync(path)) fileIo.mkdirSync(path, true);
      const probe = fileIo.openSync(path + '/in.txt',
        fileIo.OpenMode.CREATE | fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.TRUNC);
      try {
        fileIo.writeSync(probe.fd, this.hostFsToken);
      } finally {
        fileIo.closeSync(probe);
      }
    }
    hilog.info(0, 'WineTong', 'HOSTFS_HAP_INPUT_READY z=%{public}s', this.hostFsZ);
  }

  // Consumes the roundtrip probe: reads both drives' out.txt back, logs the
  // comparison, drops the probe token either way and reports failure through
  // onFailure — which the caller maps onto the session phase (the unit does
  // not own the phase). Call order of log emissions, the phase edge and the
  // token drop is exactly the former inline sequence.
  checkHostFs(onFailure: () => void): void {
    try {
      const c = fileIo.readTextSync(this.hostFsC + HOSTFS_TEST_DIR + '/out.txt').trim();
      const z = fileIo.readTextSync(this.hostFsZ + HOSTFS_TEST_DIR + '/out.txt').trim();
      const passed = c === this.hostFsToken && z === this.hostFsToken;
      hilog.info(0, 'WineTong', 'HOSTFS_HAP_ROUNDTRIP c=%{public}d z=%{public}d',
        c === this.hostFsToken ? 1 : 0, z === this.hostFsToken ? 1 : 0);
      if (!passed) onFailure();
    } catch (error) {
      hilog.error(0, 'WineTong', 'HOSTFS_HAP_READ_FAILED %{public}s', JSON.stringify(error));
      onFailure();
    }
    this.hostFsToken = '';
  }
}
