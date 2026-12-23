// SPDX-License-Identifier: GPL-2.0-or-later
import { GuestFile, GuestTools } from '../model/GuestTools';
import { ProductCard, SmallButton, Theme } from './ProductUI';

@Component
export struct GuestOperationStatus {
  @ObjectLink tools: GuestTools;

  build() {
    if (this.tools.working || this.tools.result.length > 0) {
      ProductCard() {
        Row({ space: 10 }) {
          if (this.tools.working) {
            LoadingProgress().width(22).height(22).color(Theme.accent)
          }
          Text(this.tools.working ? this.tools.progress : this.tools.result)
            .fontSize(14)
            .fontColor(this.tools.failed ? Theme.error : Theme.text)
            .layoutWeight(1)
        }
        .width('100%')
      }
    }
  }
}

@Component
export struct GuestFilesSheet {
  @ObjectLink tools: GuestTools;
  onBackToSettings: () => void = () => {};
  onDone: () => void = () => {};

  aboutToAppear(): void {
    this.tools.refresh();
  }

  build() {
    Column({ space: 10 }) {
      Row({ space: 8 }) {
        SmallButton({
          label: '返回',
          available: !this.tools.listing && !this.tools.working,
          onTap: () => {
            if (this.tools.atRoot()) this.onBackToSettings();
            else this.tools.parent();
          },
        })
        Text(this.tools.folderTitle())
          .fontSize(20)
          .fontWeight(FontWeight.Medium)
          .fontColor(Theme.text)
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
          .layoutWeight(1)
        SmallButton({ label: '完成', onTap: this.onDone })
      }
      .width('100%')
      .height(48)

      Row() {
        Text(this.tools.displayPath())
          .fontSize(13)
          .fontColor(Theme.secondary)
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
          .layoutWeight(1)
        Text(`${this.tools.files.length} 项`)
          .fontSize(13)
          .fontColor(Theme.secondary)
      }
      .width('100%')

      Stack({ alignContent: Alignment.Top }) {
        if (this.tools.listing) {
          LoadingProgress().width(30).height(30).color(Theme.accent).margin({ top: 24 })
        } else if (this.tools.listingError.length > 0 || this.tools.files.length === 0) {
          Text(this.tools.listingError || '目录为空')
            .fontSize(15)
            .fontColor(this.tools.listingError ? Theme.error : Theme.secondary)
            .margin({ top: 24 })
        } else {
          List() {
            ForEach(this.tools.files, (file: GuestFile) => {
              ListItem() {
                Row({ space: 10 }) {
                  Text(file.name)
                    .fontSize(16)
                    .fontColor(Theme.text)
                    .maxLines(2)
                    .textOverflow({ overflow: TextOverflow.Ellipsis })
                    .layoutWeight(1)
                  if (file.dir) {
                    Text('›').fontSize(22).fontColor(Theme.secondary)
                  } else {
                    Text(this.fileSize(file.size)).fontSize(13).fontColor(Theme.secondary)
                    SmallButton({
                      label: '保存',
                      available: !this.tools.working,
                      onTap: () => { this.tools.exportFile(file); },
                    })
                  }
                }
                .width('100%')
                .constraintSize({ minHeight: 52 })
                .padding({ left: 14, right: 14, top: 5, bottom: 5 })
                .onClick(() => { if (file.dir) this.tools.enterDirectory(file); })
              }
            }, (file: GuestFile) => file.name)
          }
          .divider({ strokeWidth: 1, color: Theme.border, startMargin: 14, endMargin: 14 })
          .width('100%')
          .height('100%')
        }
      }
      .width('100%')
      .layoutWeight(1)
      .backgroundColor(Theme.surface)
      .borderRadius(Theme.radiusCard)
      .clip(true)

      GuestOperationStatus({ tools: this.tools })
      Row({ space: 10 }) {
        SmallButton({
          label: '刷新',
          available: !this.tools.listing && !this.tools.working,
          onTap: () => { this.tools.refresh(); },
        })
        Blank()
        SmallButton({
          label: '上传文件',
          available: !this.tools.listing && !this.tools.working && this.tools.listingError.length === 0,
          onTap: () => { this.tools.upload(); },
        })
      }
      .width('100%')
      .padding({ top: 4, bottom: 12 })
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 4 })
  }

  private fileSize(bytes: number): string {
    if (bytes >= 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
    if (bytes >= 1024) return `${Math.round(bytes / 1024)} KB`;
    return `${bytes} B`;
  }
}
