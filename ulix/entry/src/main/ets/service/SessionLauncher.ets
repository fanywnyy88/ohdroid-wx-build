// SPDX-License-Identifier: GPL-2.0-or-later
//
// One session launch flow: waits for the page's prerequisites, resolves the
// Download grant, then calls the page's launch callback exactly once. Events
// only mark prerequisites ready; they never start the worker themselves.
import { common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { DownloadGrant } from './DownloadGrant';

// The Download grant is a convenience, so it must not hold the desktop up
// forever. A saved grant is restored synchronously; a first grant may wait
// this long, after which the session starts without the shared folder.
const DOWNLOAD_GRANT_WAIT_MS: number = 10000;

class Deferred<T> {
  readonly promise: Promise<T>;
  private settle: (value: T) => void = (_value: T): void => {};
  private resolved: boolean = false;

  constructor() {
    this.promise = new Promise<T>((resolve: (value: T) => void): void => {
      this.settle = resolve;
    });
  }

  resolve(value: T): void {
    if (this.resolved) return;
    this.resolved = true;
    this.settle(value);
  }
}

export class SessionLauncher {
  private readonly grant: DownloadGrant = new DownloadGrant();
  private readonly preferencesReady: Deferred<boolean> = new Deferred<boolean>();
  private readonly extentReady: Deferred<boolean> = new Deferred<boolean>();
  private attempt: Promise<boolean> | null = null;
  private running: boolean = false;
  private disposed: boolean = false;

  // Called once when the saved settings are loaded.
  preferencesLoaded(): void {
    this.preferencesReady.resolve(true);
  }

  // Called on every surface geometry change; only the first one releases the
  // launch, later sizes are the page's live-resize concern.
  surfaceExtentReady(): void {
    this.extentReady.resolve(true);
  }

  // Starts one launch attempt. Repeated calls while an attempt is pending or
  // while its session is running are ignored.
  start(context: common.UIAbilityContext, launch: (downloadFd: number) => boolean): void {
    if (this.disposed || this.running || this.attempt !== null) return;
    const task = this.run(context, launch);
    this.attempt = task;
    task.then((started: boolean): void => {
      this.attempt = null;
      this.running = started;
    }, (error: Error): void => {
      this.attempt = null;
      hilog.error(0x0000, 'Ulix', 'session launch failed: %{public}s', JSON.stringify(error));
    });
  }

  // The worker exited; the next maintenance start may launch a new session.
  sessionEnded(): void {
    this.running = false;
  }

  // The page is gone: no late grant may launch a worker, and the borrowed
  // directory descriptor is released.
  dispose(): void {
    this.disposed = true;
    this.grant.close();
  }

  private async run(context: common.UIAbilityContext,
    launch: (downloadFd: number) => boolean): Promise<boolean> {
    await this.preferencesReady.promise;
    await this.extentReady.promise;
    const downloadFd = await this.prepareGrant(context);
    if (this.disposed) return false;
    return launch(downloadFd);
  }

  // Resolves the Download grant for this launch: the saved URI when it still
  // opens, otherwise one silent DOWNLOAD-mode authorization bounded by
  // DOWNLOAD_GRANT_WAIT_MS. A timed-out authorization keeps running; its
  // descriptor stays in DownloadGrant for the next session.
  private async prepareGrant(context: common.UIAbilityContext): Promise<number> {
    if (this.grant.fd() >= 0) return this.grant.fd();
    if (this.grant.restore(context)) return this.grant.fd();
    const attempt = this.grant.authorize(context).then(
      (): number => {
        if (this.disposed) {
          this.grant.close();
          return -1;
        }
        const fd = this.grant.fd();
        hilog.info(0x0000, 'Ulix', 'download grant authorized fd=%{public}d', fd);
        return fd;
      },
      (error: Error): number => {
        hilog.warn(0x0000, 'Ulix', 'download grant unavailable: %{public}s', JSON.stringify(error));
        return -1;
      });
    let timer: number = -1;
    const limit = new Promise<number>((resolve: (value: number) => void): void => {
      timer = setTimeout((): void => {
        hilog.warn(0x0000, 'Ulix',
          'download grant pending after %{public}d ms; starting without it', DOWNLOAD_GRANT_WAIT_MS);
        resolve(-1);
      }, DOWNLOAD_GRANT_WAIT_MS);
    });
    try {
      return await Promise.race([attempt, limit]);
    } finally {
      clearTimeout(timer);
    }
  }
}
