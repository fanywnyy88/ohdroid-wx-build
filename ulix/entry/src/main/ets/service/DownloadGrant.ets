// Shared folder grant for Ulix: the device Download directory the guest
// mounts as its ~/Download through hostfs slot 0.
//
// The app's native syscalls cannot reach the Download path directly. The
// DOWNLOAD-mode DocumentViewPicker grants the directory silently (no dialog)
// and returns a docs URI; fileIo opens that URI into a real directory
// descriptor in this process, which native start() borrows for the hostfs
// slot. The URI is persisted so later launches restore the grant without
// the picker.
import { common } from '@kit.AbilityKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import { preferences } from '@kit.ArkData';
import { hilog } from '@kit.PerformanceAnalysisKit';

const STORE_NAME: string = 'ulix';
const URI_KEY: string = 'download_uri';

export class DownloadGrant {
  private directory: fileIo.File | null = null;

  // Borrowed directory descriptor for native start(); -1 without a grant.
  fd(): number {
    return this.directory === null ? -1 : this.directory.fd;
  }

  // Reopens the persisted grant. True when the descriptor is held.
  restore(context: common.UIAbilityContext): boolean {
    try {
      const store = preferences.getPreferencesSync(context, { name: STORE_NAME });
      const saved = store.getSync(URI_KEY, '') as string;
      if (!saved.startsWith('file://')) return false;
      const opened = fileIo.openSync(saved, fileIo.OpenMode.READ_ONLY);
      this.close();
      this.directory = opened;
      hilog.info(0x0000, 'Ulix', 'download grant restored fd=%{public}d', opened.fd);
      return true;
    } catch (error) {
      hilog.warn(0x0000, 'Ulix', 'download grant restore failed %{public}s', JSON.stringify(error));
      return false;
    }
  }

  // Silent DOWNLOAD-mode grant: the picker returns the Download directory
  // without a dialog; the URI is persisted for later launches.
  async authorize(context: common.UIAbilityContext): Promise<void> {
    const options = new picker.DocumentSaveOptions();
    options.pickerMode = picker.DocumentPickerMode.DOWNLOAD;
    const uris = await new picker.DocumentViewPicker(context).save(options);
    if (uris.length === 0) throw new Error('Download directory unavailable');
    const opened = fileIo.openSync(uris[0], fileIo.OpenMode.READ_ONLY);
    this.close();
    this.directory = opened;
    const store = preferences.getPreferencesSync(context, { name: STORE_NAME });
    store.putSync(URI_KEY, uris[0]);
    store.flush();
    hilog.info(0x0000, 'Ulix', 'download grant authorized fd=%{public}d', opened.fd);
  }

  // Releases this handle. The worker holds its own copy for the session.
  close(): void {
    if (this.directory !== null) {
      try {
        fileIo.closeSync(this.directory);
      } catch (error) {
        hilog.warn(0x0000, 'Ulix', 'download grant close failed %{public}s', JSON.stringify(error));
      }
      this.directory = null;
    }
  }
}
