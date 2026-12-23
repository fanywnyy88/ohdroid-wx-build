import { LaunchSettings } from '../service/AppLibraryStore';

@CustomDialog
export struct LaunchSettingsDialog {
  controller?: CustomDialogController;
  entryName: string = '';
  drive: string = 'C';
  temporary: boolean = false;
  initialArguments: string = '';
  initialDirectory: string = '';
  initialVersion: number = 0;
  initialRenderer: number = 0;
  renderers: number[] = [0];
  onApply: (options: LaunchSettings) => Promise<boolean> = async () => false;
  @State private args: string = '';
  @State private directory: string = '';
  @State private version: number = 0;
  @State private renderer: number = 0;
  @State private applying: boolean = false;
  private readonly versions: SelectOption[] = [
    { value: $r('app.string.launch_version_default') }, { value: 'Windows XP' }, { value: 'Windows 7' },
    { value: 'Windows 8.1' }, { value: 'Windows 10' }, { value: 'Windows 11' }
  ];

  aboutToAppear(): void {
    this.args = this.initialArguments;
    this.directory = this.initialDirectory;
    this.version = this.initialVersion;
    this.renderer = this.renderers.includes(this.initialRenderer) ? this.initialRenderer : 0;
  }

  private rendererOptions(): SelectOption[] {
    const values: SelectOption[] = [{ value: $r('app.string.launch_renderer_default') },
      { value: 'WineD3D · OpenGL' }, { value: 'WineD3D · Vulkan' }, { value: 'DXVK · Vulkan' }];
    return this.renderers.map((id: number): SelectOption => values[id]);
  }

  private rendererIndex(): number {
    return Math.max(0, this.renderers.indexOf(this.renderer));
  }

  private async apply(): Promise<void> {
    if (this.applying) return;
    this.applying = true;
    try {
      if (await this.onApply({ argumentsText: this.args, directory: this.directory,
        windowsVersion: this.version, renderer: this.renderer })) this.controller?.close();
    } finally {
      this.applying = false;
    }
  }

  build() {
    Scroll() {
      Column({ space: 12 }) {
        Text(this.temporary ? $r('app.string.launch_once') : $r('app.string.launch_settings'))
          .fontSize(20).fontWeight(FontWeight.Medium).fontColor($r('app.color.text_primary'))
        Text(this.entryName).fontSize(13).fontColor($r('app.color.text_secondary')).maxLines(2)
        Text($r('app.string.launch_arguments')).fontSize(14).fontColor($r('app.color.text_primary'))
        TextInput({ text: this.args, placeholder: '-windowed' })
          .maxLength(2048)
          .onChange((value: string) => { this.args = value; })
        Text($r('app.string.launch_directory')).fontSize(14).fontColor($r('app.color.text_primary'))
        TextInput({ text: this.directory, placeholder: this.drive + ':\\' })
          .maxLength(1024)
          .onChange((value: string) => { this.directory = value; })
        if (!this.temporary) {
          Text($r('app.string.launch_windows_version')).fontSize(14).fontColor($r('app.color.text_primary'))
          Select(this.versions)
            .selected(Math.max(0, this.version - 1))
            .value(this.versions[Math.max(0, this.version - 1)].value)
            .onSelect((index: number) => { this.version = index + 1; })
            .width('100%')
          Text($r('app.string.launch_windows_scope')).fontSize(12).fontColor($r('app.color.text_secondary'))
        }
        Text($r('app.string.launch_renderer')).fontSize(14).fontColor($r('app.color.text_primary'))
        Select(this.rendererOptions())
          .selected(this.rendererIndex())
          .value(this.rendererOptions()[this.rendererIndex()].value)
          .onSelect((index: number) => { this.renderer = this.renderers[index]; })
          .width('100%')
        if (this.renderers.length === 1) {
          Text($r('app.string.launch_renderer_unavailable')).fontSize(12).fontColor($r('app.color.text_secondary'))
        }
        Row({ space: 10 }) {
          Button($r('app.string.dialog_cancel'))
            .layoutWeight(1)
            .backgroundColor($r('app.color.control_background'))
            .fontColor($r('app.color.text_primary'))
            .onClick(() => { this.controller?.close(); })
          Button(this.temporary ? $r('app.string.library_menu_launch') : $r('app.string.files_rename_confirm'))
            .layoutWeight(1)
            .enabled(!this.applying)
            .onClick(() => { this.apply(); })
        }
        .width('100%')
      }
      .width('100%')
      .padding(20)
      .alignItems(HorizontalAlign.Start)
    }
    .constraintSize({ maxHeight: '80%' })
    .backgroundColor($r('app.color.overlay_background'))
    .borderRadius(12)
  }
}
