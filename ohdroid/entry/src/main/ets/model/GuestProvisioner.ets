// SPDX-License-Identifier: GPL-2.0-or-later
// Installs the APKs packaged under rawfile/provision on the first boot of a
// data disk. Single APKs stream through the terminal's install descriptor;
// a split set is staged to the App cache, checked against its manifest
// SHA-256, pushed to the guest and committed through a PackageManager
// install session. A launch failure is logged, never fatal to provisioning.
import { common } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { cryptoFramework } from '@kit.CryptoArchitectureKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { util } from '@kit.ArkTS';
import terminal from 'libohdroid_terminal.so';

const MANIFEST: string = 'provision/provision.json';
const MARKER: string = '/data/local/tmp/.ohdroid-provision';
const REMOTE_DIR: string = '/data/local/tmp/ohdroid-install';
const RETRIES: number = 5;
const RETRY_MS: number = 15000;
const COPY_CHUNK: number = 1024 * 1024;
const STAGE_SLOW_MS: number = 30000;
// dex2oat of a large app can stay quiet for longer than a plain shell command.
const COMPILE_IDLE_MS: number = 20 * 60 * 1000;

interface ProvisionSplit {
  apk: string;
  sha256: string;
}

interface ProvisionApp {
  apk: string;
  splits?: ProvisionSplit[];
  label: string;
  package: string;
  versionCode: number;
  sha256: string;
  root?: boolean;
  launch?: boolean;
  component?: string;
  compile?: string;
}

interface ProvisionManifest {
  schema: number;
  bundle: string;
  apps: ProvisionApp[];
  grants: string[][];
  disable?: string[];
}

interface StagedPart {
  name: string;
  remote: string;
  size: number;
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
    hilog.info(0x0000, 'OhdroidProvision', 'start %{public}s', rootEnabled ? 'root' : 'clean');
    try {
      let manifest: ProvisionManifest;
      try {
        manifest = this.readManifest();
      } catch (err) {
        // No packaged manifest means a plain Ohdroid build: stay quiet.
        hilog.info(0x0000, 'OhdroidProvision', 'no provision manifest, skip: %{public}s',
          message(err as Object));
        this.status = '';
        return;
      }
      this.status = '正在检查预置应用…';
      for (let attempt = 0; attempt < RETRIES && generation === this.generation; ++attempt) {
        if (attempt > 0) {
          await this.sleep(RETRY_MS);
          if (generation !== this.generation) return;
        }
        try {
          if (await this.run(manifest, generation, rootEnabled)) {
            this.status = '预置应用已就绪';
            this.installed = true;
            hilog.info(0x0000, 'OhdroidProvision', 'preinstalled apps are ready');
            // Show the ready pill briefly, then give the whole window back.
            setTimeout(() => {
              if (generation === this.generation) this.installed = false;
            }, 6000);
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
      throw new Error(problem || '预置应用安装超时');
    } catch (err) {
      if (generation !== this.generation) return;
      this.failed = true;
      this.status = '预置应用安装失败，可在 Android 中手动导入 APK';
      hilog.error(0x0000, 'OhdroidProvision', 'cannot install preinstalled apps: %{public}s',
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
    // grants may be empty: normal permissions are granted at install time and
    // runtime prompts stay with the user inside Android.
    if (manifest.schema !== 2 || manifest.bundle.length === 0 ||
        manifest.apps.length === 0) {
      throw new Error('预置应用清单无效');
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
      hilog.info(0x0000, 'OhdroidProvision', 'marker exists, skip %{public}s', wanted);
      this.rootApplied = rootEnabled;
      return true;
    }
    for (const app of manifest.apps) {
      if (generation !== this.generation) return false;
      if (app.root && !rootEnabled) continue;
      const installed = await this.installedVersion(app.package);
      if (generation !== this.generation) return false;
      if (installed >= app.versionCode) {
        if (installed > app.versionCode) {
          hilog.info(0x0000, 'OhdroidProvision',
            'installed version %{public}d is newer than provisioned %{public}d; skip',
            installed, app.versionCode);
        }
        continue;
      }
      this.status = '正在安装预置应用…';
      await this.install(app);
      if (generation !== this.generation) return false;
      hilog.info(0x0000, 'OhdroidProvision', 'install success %{public}s', app.package);
    }
    if (generation !== this.generation) return false;
    if (manifest.grants.length > 0) {
      this.status = '正在配置预置应用…';
      for (const grant of manifest.grants) {
        if (generation !== this.generation) return false;
        if (grant.length !== 2) continue;
        try {
          await terminal.adbShell(`pm grant ${grant[0]} ${grant[1]}`);
        } catch (err) {
          // A permission the package does not declare on this release is not
          // an install failure.
          hilog.warn(0x0000, 'OhdroidProvision', 'grant %{public}s skipped: %{public}s',
            grant[1], message(err as Object));
        }
      }
    }
    if (generation !== this.generation) return false;
    const disable = manifest.disable ?? [];
    if (disable.length > 0) {
      this.status = '正在裁剪无关预置应用…';
      for (const name of disable) {
        if (generation !== this.generation) return false;
        try {
          const output = await terminal.adbShell(`pm disable-user --user 0 ${name}`);
          hilog.info(0x0000, 'OhdroidProvision', 'disable %{public}s: %{public}s',
            name, output.trim());
        } catch (err) {
          hilog.info(0x0000, 'OhdroidProvision', 'disable %{public}s skipped: %{public}s',
            name, message(err as Object));
        }
      }
    }
    if (generation !== this.generation) return false;
    for (const app of manifest.apps) {
      if (generation !== this.generation) return false;
      await this.precompile(app);
    }
    if (generation !== this.generation) return false;
    for (const app of manifest.apps) {
      if (generation !== this.generation) return false;
      if (app.launch === true) await this.launch(app);
    }
    if (generation !== this.generation) return false;
    await terminal.adbShell(`echo ${wanted} > ${MARKER}`);
    if (generation !== this.generation) return false;
    this.rootApplied = rootEnabled;
    return true;
  }

  private async install(app: ProvisionApp): Promise<void> {
    const splits = app.splits ?? [];
    if (splits.length === 0) {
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
      return;
    }
    await this.installSplits(app, splits);
  }

  private async installSplits(app: ProvisionApp, splits: ProvisionSplit[]): Promise<void> {
    const context = this.context!;
    const dir = `${context.cacheDir}/ohdroid-install`;
    this.clearDir(dir);
    try {
      fs.mkdirSync(dir);
    } catch (err) {
      // Already present from an earlier attempt.
    }
    try {
      await terminal.adbShell(`rm -rf ${REMOTE_DIR} && mkdir -p ${REMOTE_DIR}`);
    } catch (err) {
      throw new Error(`无法准备安装目录：${message(err as Object)}`);
    }
    const sources: ProvisionSplit[] = [{ apk: app.apk, sha256: app.sha256 }, ...splits];
    const parts: StagedPart[] = [];
    try {
      for (let index = 0; index < sources.length; ++index) {
        const source = sources[index];
        const name = index === 0 ? 'base.apk' : source.apk.substring(source.apk.lastIndexOf('/') + 1);
        const local = `${dir}/${name}`;
        const asset = `provision/${source.apk}`;
        let actual = '';
        try {
          actual = this.stageRaw(asset, local);
        } catch (err) {
          const code = (err as BusinessError).code;
          if (code === 28) {
            hilog.error(0x0000, 'OhdroidProvision', 'cache full for %{public}s', asset);
            throw new Error('宿主缓存空间不足，无法推送预置包');
          }
          throw new Error(`准备 ${source.apk} 失败：${message(err as Object)}`);
        }
        if (actual !== source.sha256) {
          hilog.error(0x0000, 'OhdroidProvision',
            'sha256 mismatch for %{public}s expected %{public}s got %{public}s',
            asset, source.sha256, actual);
          try {
            fs.unlinkSync(local);
          } catch (err) {
            hilog.warn(0x0000, 'OhdroidProvision', 'cannot remove %{public}s: %{public}s',
              local, message(err as Object));
          }
          throw new Error(`${source.apk} 校验失败`);
        }
        const size = fs.statSync(local).size;
        const remote = `${REMOTE_DIR}/${name}`;
        await terminal.adbPush(local, remote);
        try {
          fs.unlinkSync(local);
        } catch (err) {
          hilog.warn(0x0000, 'OhdroidProvision', 'cannot remove %{public}s: %{public}s',
            local, message(err as Object));
        }
        parts.push({ name, remote, size });
        hilog.info(0x0000, 'OhdroidProvision', 'staged %{public}s (%{public}s bytes)',
          asset, String(size));
      }
      let total = 0;
      for (const part of parts) total += part.size;
      const created = await terminal.adbShell(`pm install-create -r -S ${total}`);
      const found = created.match(/\[(\d+)\]/);
      if (found === null) {
        hilog.error(0x0000, 'OhdroidProvision', 'install-create: %{public}s', created.trim());
        throw new Error(`install-create：${created.trim()}`);
      }
      const session = found[1];
      let committed = false;
      try {
        for (const part of parts) {
          const written = await terminal.adbShell(
            `pm install-write -S ${part.size} ${session} ${part.name} ${part.remote}`);
          if (!written.includes('Success')) {
            hilog.error(0x0000, 'OhdroidProvision', 'install-write %{public}s: %{public}s',
              part.name, written.trim());
            throw new Error(`install-write ${part.name}：${written.trim()}`);
          }
        }
        const result = (await terminal.adbShell(`pm install-commit ${session}`)).trim();
        if (!result.includes('Success')) {
          hilog.error(0x0000, 'OhdroidProvision', 'install-commit: %{public}s', result);
          throw new Error(`install-commit：${result}`);
        }
        committed = true;
      } finally {
        if (!committed) {
          try {
            await terminal.adbShell(`pm install-abandon ${session}`);
          } catch (err) {
            hilog.warn(0x0000, 'OhdroidProvision', 'install-abandon: %{public}s',
              message(err as Object));
          }
        }
      }
    } finally {
      try {
        await terminal.adbShell(`rm -rf ${REMOTE_DIR}`);
      } catch (err) {
        hilog.warn(0x0000, 'OhdroidProvision', 'cannot clean %{public}s: %{public}s',
          REMOTE_DIR, message(err as Object));
      }
      this.clearDir(dir);
    }
  }

  private clearDir(path: string): void {
    try {
      const names = fs.listFileSync(path);
      for (const name of names) {
        try {
          fs.unlinkSync(`${path}/${name}`);
        } catch (err) {
          hilog.warn(0x0000, 'OhdroidProvision', 'cannot remove %{public}s/%{public}s: %{public}s',
            path, name, message(err as Object));
        }
      }
      try {
        fs.rmdirSync(path);
      } catch (err) {
        // Not empty or already gone; the next run clears it again.
      }
    } catch (err) {
      // The directory has not been created yet.
    }
  }

  // Copies a rawfile to a cache file and hashes the same bytes on the way,
  // so a mismatch leaves no accepted copy behind.
  private stageRaw(asset: string, target: string): string {
    const manager = this.context!.resourceManager;
    const raw = manager.getRawFdSync(asset);
    const started = Date.now();
    const md = cryptoFramework.createMd('SHA256');
    const out = fs.openSync(target, fs.OpenMode.CREATE | fs.OpenMode.TRUNC |
      fs.OpenMode.WRITE_ONLY);
    try {
      const buffer = new ArrayBuffer(COPY_CHUNK);
      let position = raw.offset;
      const end = raw.offset + raw.length;
      while (position < end) {
        const read = fs.readSync(raw.fd, buffer,
          { offset: position, length: Math.min(buffer.byteLength, end - position) });
        if (read <= 0) break;
        const blob: cryptoFramework.DataBlob = { data: new Uint8Array(buffer, 0, read) };
        md.updateSync(blob);
        fs.writeSync(out.fd, buffer, { offset: 0, length: read });
        position += read;
      }
      if (position < end) throw new Error(`读取 ${asset} 不完整`);
      const digest = md.digestSync();
      let hex = '';
      for (let index = 0; index < digest.data.length; ++index) {
        hex += digest.data[index].toString(16).padStart(2, '0');
      }
      return hex;
    } finally {
      try {
        fs.closeSync(out);
      } catch (err) {
        hilog.warn(0x0000, 'OhdroidProvision', 'cannot close %{public}s: %{public}s',
          target, message(err as Object));
      }
      try {
        manager.closeRawFdSync(asset);
      } catch (err) {
        hilog.warn(0x0000, 'OhdroidProvision', 'cannot close %{public}s: %{public}s',
          asset, message(err as Object));
      }
      const elapsed = Date.now() - started;
      if (elapsed > STAGE_SLOW_MS) {
        hilog.warn(0x0000, 'OhdroidProvision', 'stage %{public}s slow: %{public}d ms',
          asset, elapsed);
      }
    }
  }

  // Compiles the provisioned package ahead of its first launch. The shell
  // call carries its own idle budget because dex2oat may stay quiet for far
  // longer than an ordinary adb shell command.
  private async precompile(app: ProvisionApp): Promise<void> {
    const filter = app.compile;
    if (filter === undefined || filter.length === 0) return;
    this.status = '正在预编译预置应用…';
    try {
      const output = await terminal.adbShell(
        `cmd package compile -m ${filter} -f --user 0 ${app.package} 2>&1`,
        COMPILE_IDLE_MS);
      hilog.info(0x0000, 'OhdroidProvision', 'precompile %{public}s: %{public}s',
        app.package, output.trim());
    } catch (err) {
      hilog.warn(0x0000, 'OhdroidProvision', 'precompile %{public}s skipped: %{public}s',
        app.package, message(err as Object));
    }
  }

  private async launch(app: ProvisionApp): Promise<void> {
    const tries: string[] = [
      `monkey -p ${app.package} -c android.intent.category.LAUNCHER 1`,
    ];
    if (app.component !== undefined && app.component.length > 0) {
      tries.push(`am start -n ${app.component}`);
    }
    for (const command of tries) {
      try {
        hilog.info(0x0000, 'OhdroidProvision', 'launch attempt %{public}s', command);
        const output = await terminal.adbShell(
          `${command} >/dev/null 2>&1; echo LAUNCHED=$?`);
        if (output.includes('LAUNCHED=0')) {
          hilog.info(0x0000, 'OhdroidProvision', 'launched %{public}s', app.package);
          return;
        }
      } catch (err) {
        hilog.warn(0x0000, 'OhdroidProvision', 'launch attempt failed: %{public}s',
          message(err as Object));
      }
    }
    hilog.warn(0x0000, 'OhdroidProvision',
      'cannot auto-launch %{public}s; it can be opened manually', app.package);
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
