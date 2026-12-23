// SPDX-License-Identifier: GPL-2.0-or-later
// Installs the APKs packaged under rawfile/provision on the first boot of a
// data disk: microG Services and microG Companion, plus Magisk when root is
// enabled. The install path streams the bundled APKs by descriptor.
import { common } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { util } from '@kit.ArkTS';
import terminal from 'libohdroid_terminal.so';

const MANIFEST: string = 'provision/provision.json';
const MARKER: string = '/data/local/tmp/.ohdroid-provision';
const RETRIES: number = 5;
const RETRY_MS: number = 15000;

interface ProvisionApp {
  apk: string;
  label: string;
  package: string;
  versionCode: number;
  sha256: string;
  root?: boolean;
}

interface ProvisionManifest {
  schema: number;
  bundle: string;
  apps: ProvisionApp[];
  grants: string[][];
}

function message(error: Object): string {
  return error instanceof Error ? error.message : JSON.stringify(error);
}

@Observed
export class GuestProvisioner {
  status: string = '';
  working: boolean = false;
  failed: boolean = false;
  installed: boolean = false;
  // The root mode the last successful reconcile ran with. A switch flipped
  // since then has not reached the guest yet.
  rootApplied: boolean = false;

  private context?: common.UIAbilityContext;
  private generation: number = 0;
  private manifest?: ProvisionManifest;
  private activeRun?: Promise<void>;

  attach(context: common.UIAbilityContext): void {
    this.context = context;
    this.generation += 1;
  }

  reset(): void {
    this.generation += 1;
    this.working = false;
    this.failed = false;
    this.installed = false;
    this.rootApplied = false;
    this.status = '';
  }

  ensure(rootEnabled: boolean): Promise<void> {
    const generation = this.generation;
    // The previous session can still be closing its APK descriptor after a
    // reboot. Wait for that transfer to end before reusing the guest path.
    const run = (this.activeRun ?? Promise.resolve()).then(async () => {
      if (generation === this.generation && this.context !== undefined) {
        await this.provision(rootEnabled, generation);
      }
    });
    this.activeRun = run;
    return run;
  }

  private async provision(rootEnabled: boolean, generation: number): Promise<void> {
    this.working = true;
    this.failed = false;
    this.installed = false;
    let problem = '';
    try {
      const manifest = this.readManifest();
      this.status = '正在检查系统组件…';
      for (let attempt = 0; attempt < RETRIES && generation === this.generation; ++attempt) {
        if (attempt > 0) {
          await this.sleep(RETRY_MS);
          if (generation !== this.generation) return;
        }
        try {
          if (await this.run(manifest, generation, rootEnabled)) {
            this.status = '系统组件已就绪';
            this.installed = true;
            hilog.info(0x0000, 'OhdroidProvision', 'system components are ready');
            return;
          }
          return;
        } catch (err) {
          if (generation !== this.generation) return;
          problem = message(err as Object);
          hilog.warn(0x0000, 'OhdroidProvision', 'install attempt %{public}d: %{public}s',
            attempt + 1, problem);
        }
      }
      throw new Error(problem || '系统组件安装超时');
    } catch (err) {
      if (generation !== this.generation) return;
      this.failed = true;
      this.status = '系统组件安装失败';
      hilog.error(0x0000, 'OhdroidProvision', 'cannot install system components: %{public}s',
        message(err as Object));
    } finally {
      if (generation === this.generation) this.working = false;
    }
  }

  private readManifest(): ProvisionManifest {
    if (this.manifest !== undefined) return this.manifest;
    const bytes = this.context!.resourceManager.getRawFileContentSync(MANIFEST);
    const text = util.TextDecoder.create('utf-8').decodeToString(bytes);
    const manifest = JSON.parse(text) as ProvisionManifest;
    if (manifest.schema !== 2 || manifest.bundle.length === 0 ||
        manifest.apps.length === 0 || manifest.grants.length === 0) {
      throw new Error('系统组件清单无效');
    }
    this.manifest = manifest;
    return manifest;
  }

  private async run(manifest: ProvisionManifest, generation: number,
                    rootEnabled: boolean): Promise<boolean> {
    const wanted = `${manifest.bundle}:${rootEnabled ? 'root' : 'clean'}`;
    const marker = (await terminal.adbShell(`cat ${MARKER} 2>/dev/null`)).trim();
    if (generation !== this.generation) return false;
    if (marker === wanted) {
      this.rootApplied = rootEnabled;
      return true;
    }
    for (const app of manifest.apps) {
      if (generation !== this.generation) return false;
      if (app.root && !rootEnabled) continue;
      if (await this.installedVersion(app.package) >= app.versionCode) continue;
      if (generation !== this.generation) return false;
      this.status = '正在安装系统组件…';
      const path = `provision/${app.apk}`;
      const descriptor = this.context!.resourceManager.getRawFdSync(path);
      try {
        const output = (await terminal.adbInstallFd(descriptor.fd, descriptor.offset,
          descriptor.length)).trim();
        if (!output.split('\n').some((line: string): boolean => line.trim() === 'Success')) {
          throw new Error(`${app.label} 安装失败：${output}`);
        }
      } finally {
        try {
          this.context!.resourceManager.closeRawFdSync(path);
        } catch (err) {
          hilog.warn(0x0000, 'OhdroidProvision', 'cannot close %{public}s: %{public}s',
            path, message(err as Object));
        }
      }
      hilog.info(0x0000, 'OhdroidProvision', 'installed %{public}s', app.package);
    }
    if (generation !== this.generation) return false;
    this.status = '正在配置系统组件…';
    for (const grant of manifest.grants) {
      if (generation !== this.generation) return false;
      if (grant.length !== 2) continue;
      try {
        await terminal.adbShell(`pm grant ${grant[0]} ${grant[1]}`);
      } catch (err) {
        // A permission microG does not declare on this release is not an
        // install failure; its self-check lists what it still lacks.
        hilog.info(0x0000, 'OhdroidProvision', 'grant %{public}s skipped: %{public}s',
          grant[1], message(err as Object));
      }
    }
    if (generation !== this.generation) return false;
    await terminal.adbShell(`echo ${wanted} > ${MARKER}`);
    if (generation !== this.generation) return false;
    this.rootApplied = rootEnabled;
    return true;
  }

  private async installedVersion(packageName: string): Promise<number> {
    const output = await terminal.adbShell(`pm list packages --show-versioncode ${packageName}`);
    const line = output.split('\n').find((item: string): boolean =>
      item.trim().startsWith(`package:${packageName} `));
    if (line === undefined) return -1;
    const match = line.match(/versionCode:(\d+)/);
    return match === null ? -1 : Number(match[1]);
  }

  private sleep(ms: number): Promise<void> {
    return new Promise<void>((resolve) => {
      setTimeout(() => resolve(), ms);
    });
  }
}
