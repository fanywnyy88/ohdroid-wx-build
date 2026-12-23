// SPDX-License-Identifier: GPL-2.0-or-later
import { common } from '@kit.AbilityKit';
import { promptAction } from '@kit.ArkUI';
import { fileIo as fs, picker } from '@kit.CoreFileKit';
import terminal from 'libohdroid_terminal.so';

const ROOT: string = '/sdcard';
const TEMPORARY_FILE: string = 'ohdroid-guest-transfer.tmp';
const REPORT_FILE: string = 'ohdroid-report.zip';

export class GuestFile {
  name: string;
  dir: boolean;
  size: number;

  constructor(name: string, dir: boolean, size: number) {
    this.name = name;
    this.dir = dir;
    this.size = size;
  }
}

function message(error: Object): string {
  return error instanceof Error ? error.message : JSON.stringify(error);
}

function usableName(name: string): boolean {
  return name.length > 0 && name !== '.' && name !== '..' &&
    !name.includes('/') && !name.includes('\x00') && !name.includes('\n') && !name.includes('\r');
}

async function copyFile(source: string, destination: string): Promise<void> {
  const input = await fs.open(source, fs.OpenMode.READ_ONLY);
  try {
    const output = await fs.open(destination, fs.OpenMode.CREATE | fs.OpenMode.TRUNC | fs.OpenMode.WRITE_ONLY);
    try {
      await fs.copyFile(input.fd, output.fd);
      await fs.fsync(output.fd);
    } finally {
      await fs.close(output);
    }
  } finally {
    await fs.close(input);
  }
}

@Observed
export class GuestTools {
  path: string = ROOT;
  files: GuestFile[] = [];
  listing: boolean = false;
  listingError: string = '';
  working: boolean = false;
  progress: string = '';
  result: string = '';
  failed: boolean = false;
  reportName: string = '';

  private context?: common.UIAbilityContext;
  private running: boolean = false;
  private generation: number = 0;

  attach(context: common.UIAbilityContext): void {
    this.context = context;
  }

  setRunning(on: boolean): void {
    if (this.running === on) return;
    this.running = on;
    this.generation += 1;
    this.path = ROOT;
    this.files = [];
    this.listingError = '';
    this.result = '';
  }

  atRoot(): boolean {
    return this.path === ROOT;
  }

  folderTitle(): string {
    return this.atRoot() ? '内部存储' : this.path.substring(this.path.lastIndexOf('/') + 1);
  }

  displayPath(): string {
    return '内部存储' + this.path.substring(ROOT.length);
  }

  private child(name: string): string {
    return this.path + '/' + name;
  }

  enterDirectory(file: GuestFile): void {
    if (!file.dir || this.listing || this.working || !this.running) return;
    this.path = this.child(file.name);
    this.files = [];
    this.refresh();
  }

  parent(): void {
    if (this.atRoot() || this.listing || this.working || !this.running) return;
    this.path = this.path.substring(0, this.path.lastIndexOf('/'));
    this.files = [];
    this.refresh();
  }

  async refresh(): Promise<void> {
    if (this.working) return;
    await this.list();
  }

  private async list(): Promise<void> {
    if (!this.running || this.listing) return;
    this.listing = true;
    this.listingError = '';
    const generation = this.generation;
    try {
      const text = await terminal.adbList(this.path);
      if (generation !== this.generation) return;
      const rows: GuestFile[] = [];
      for (const line of text.split('\n')) {
        const parts = line.split('\t');
        if (parts.length < 4) continue;
        const name = parts.slice(3).join('\t');
        if (usableName(name)) rows.push(new GuestFile(name, (Number(parts[0]) & 0xF000) === 0x4000, Number(parts[1])));
      }
      rows.sort((a: GuestFile, b: GuestFile): number =>
        a.dir === b.dir ? a.name.localeCompare(b.name) : a.dir ? -1 : 1);
      this.files = rows;
    } catch (err) {
      if (generation === this.generation) this.listingError = message(err as Object);
    } finally {
      this.listing = false;
    }
  }

  async installApk(): Promise<void> {
    await this.perform('正在选择 APK…', async (context: common.UIAbilityContext, generation: number) => {
      const uri = await this.pickFile(context, true);
      if (uri === '' || !this.current(generation)) return '';
      const temporary = this.temporaryFile(context);
      this.progress = '正在准备 APK…';
      await copyFile(uri, temporary);
      if (!this.current(generation)) return '';
      this.progress = '正在向 Android 传输并安装 APK…';
      const output = (await terminal.adbInstall(temporary)).trim();
      if (!output.split('\n').some((line: string): boolean => line.trim() === 'Success')) {
        throw new Error(output || 'Android 未返回安装结果');
      }
      return 'APK 已安装';
    });
  }

  async upload(): Promise<void> {
    await this.perform('正在选择要上传的文件…', async (context: common.UIAbilityContext, generation: number) => {
      const uri = await this.pickFile(context, false);
      if (uri === '' || !this.current(generation)) return '';
      const name = decodeURIComponent(uri.substring(uri.lastIndexOf('/') + 1).split('?')[0]);
      if (!usableName(name)) throw new Error('无法读取文件名');
      const entries = await terminal.adbList(this.path);
      if (!this.current(generation)) return '';
      if (entries.split('\n').some((line: string): boolean => line.split('\t').slice(3).join('\t') === name)) {
        const answer = await promptAction.showDialog({
          title: '替换同名文件？',
          message: `当前目录已经有「${name}」。`,
          buttons: [{ text: '取消', color: '#7E8B96' }, { text: '替换', color: '#8DDFBA' }],
        });
        if (answer.index !== 1 || !this.current(generation)) return '';
      }
      const temporary = this.temporaryFile(context);
      this.progress = '正在准备上传…';
      await copyFile(uri, temporary);
      if (!this.current(generation)) return '';
      this.progress = `正在上传 ${name}…`;
      await terminal.adbPush(temporary, this.child(name));
      if (this.current(generation)) await this.list();
      return `已上传 ${name}`;
    });
  }

  async exportFile(file: GuestFile): Promise<void> {
    if (file.dir || !usableName(file.name)) return;
    await this.perform('正在选择保存位置…', async (context: common.UIAbilityContext, generation: number) => {
      const destination = await this.saveDestination(context, file.name);
      if (destination === '' || !this.current(generation)) return '';
      const temporary = this.temporaryFile(context);
      this.progress = `正在从 Android 读取 ${file.name}…`;
      await terminal.adbPull(this.child(file.name), temporary);
      if (!this.current(generation)) return '';
      this.progress = '正在保存到所选位置…';
      await copyFile(temporary, destination);
      return `已保存 ${file.name}`;
    });
  }

  async createReport(): Promise<void> {
    await this.perform('Android 正在生成错误报告，可能需要几分钟…',
      async (context: common.UIAbilityContext, generation: number) => {
        const output = await terminal.adbShell('bugreportz -p');
        if (!this.current(generation)) return '';
        let report = '';
        let failure = '';
        for (const raw of output.split('\n')) {
          const line = raw.trim();
          if (line.startsWith('OK:')) report = line.substring(3);
          else if (line.startsWith('FAIL:')) failure = line.substring(5);
        }
        const name = report.substring(report.lastIndexOf('/') + 1);
        if (!report.startsWith('/') || !usableName(name)) {
          throw new Error(failure || 'Android 没有返回错误报告');
        }
        this.progress = '正在从 Android 读取报告…';
        const temporary = this.temporaryFile(context);
        const size = await terminal.adbPull(report, temporary);
        if (!this.current(generation)) return '';
        if (size <= 0) throw new Error('错误报告为空');
        await fs.rename(temporary, context.cacheDir + '/' + REPORT_FILE);
        this.reportName = name;
        return '错误报告已生成，可以导出';
      });
  }

  async exportReport(): Promise<void> {
    if (this.reportName === '') return;
    await this.perform('正在选择报告保存位置…', async (context: common.UIAbilityContext, generation: number) => {
      const destination = await this.saveDestination(context, this.reportName);
      if (destination === '' || !this.current(generation)) return '';
      this.progress = '正在导出错误报告…';
      await copyFile(context.cacheDir + '/' + REPORT_FILE, destination);
      return '错误报告已导出';
    });
  }

  private current(generation: number): boolean {
    return this.running && generation === this.generation;
  }

  private async perform(initial: string,
    operation: (context: common.UIAbilityContext, generation: number) => Promise<string>): Promise<void> {
    const context = this.context;
    if (context === undefined || !this.running || this.working || this.listing) return;
    const generation = this.generation;
    this.working = true;
    this.progress = initial;
    this.result = '';
    this.failed = false;
    try {
      const result = await operation(context, generation);
      if (this.current(generation)) this.result = result;
    } catch (err) {
      if (this.current(generation)) {
        this.result = message(err as Object);
        this.failed = true;
      }
    } finally {
      try {
        await fs.unlink(this.temporaryFile(context));
      } catch (err) {
        // The picker may have been cancelled before opening a temporary file.
      }
      this.progress = '';
      this.working = false;
    }
  }

  private temporaryFile(context: common.UIAbilityContext): string {
    return context.cacheDir + '/' + TEMPORARY_FILE;
  }

  private async pickFile(context: common.UIAbilityContext, apk: boolean): Promise<string> {
    const options = new picker.DocumentSelectOptions();
    options.maxSelectNumber = 1;
    if (apk) options.fileSuffixFilters = ['APK|.apk'];
    const uris = await new picker.DocumentViewPicker(context).select(options);
    return uris[0] ?? '';
  }

  private async saveDestination(context: common.UIAbilityContext, name: string): Promise<string> {
    const options = new picker.DocumentSaveOptions();
    options.newFileNames = [name];
    const uris = await new picker.DocumentViewPicker(context).save(options);
    return uris[0] ?? '';
  }
}
