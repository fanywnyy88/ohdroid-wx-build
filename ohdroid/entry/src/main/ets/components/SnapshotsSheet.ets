// SPDX-License-Identifier: GPL-2.0-or-later
// The data disk's snapshots: take one, restore one, rename or delete one.
// The guest stays stopped while a snapshot is taken or restored, so the copy
// is consistent. A snapshot is a full copy of the disk; this filesystem has
// no copy-on-write, and the sheet says what a copy costs.
import { Phase, SessionModel, SnapshotInfo } from '../model/SessionModel';
import { ProductButton, ProductCard, SectionLabel, SmallButton, Theme } from './ProductUI';

function snapshotSpace(bytes: number): string {
  if (bytes >= 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024 * 1024)).toFixed(1)} GB`;
  return `${Math.round(bytes / (1024 * 1024))} MB`;
}

function snapshotTime(ms: number): string {
  const date = new Date(ms);
  const pad = (value: number): string => (value < 10 ? `0${value}` : `${value}`);
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())} ` +
    `${pad(date.getHours())}:${pad(date.getMinutes())}`;
}

@Component
export struct SnapshotsSheet {
  @ObjectLink model: SessionModel;
  onDone: () => void = () => {};
  @State private renamingId: string = '';
  @State private renameText: string = '';
  // The take prompt: Andarium asks for an optional name before it copies.
  @State private naming: boolean = false;
  @State private newName: string = '';

  aboutToAppear(): void {
    this.model.snapshotsNote = '';
    this.model.refreshSnapshots();
  }

  build() {
    Stack({ alignContent: Alignment.Center }) {
      Column() {
        Row() {
          Text('快照')
            .fontSize(20)
            .fontWeight(FontWeight.Medium)
            .fontColor(Theme.text)
          Blank()
          SmallButton({ label: '完成', onTap: this.onDone })
        }
        .width('100%')
        .height(48)
        .alignItems(VerticalAlign.Center)

        Scroll() {
        Column({ space: 18 }) {
          SectionLabel({ label: '数据盘' })
          ProductCard() {
            Column({ space: 2 }) {
              Text('快照')
                .fontSize(16)
                .fontColor(Theme.text)
              Text(this.model.snapshots.length === 0 ? '还没有快照' :
                `${this.model.snapshots.length} 个 · ${snapshotSpace(this.model.snapshotsSpace)}`)
                .fontSize(13)
                .fontColor(Theme.secondary)
            }
            .width('100%')
            .alignItems(HorizontalAlign.Start)

            Text('快照完整复制 Android 数据盘，只保存应用与系统数据，不含运行内存。恢复后仍需重启 Android，快照不参与开机、不缩短启动时间；此设备没有写时复制，每个快照占用与数据盘相同的空间。')
              .fontSize(12)
              .fontColor(Theme.secondary)
              .margin({ top: 10 })

            if (this.model.snapshotsBusy) {
              Row({ space: 10 }) {
                LoadingProgress()
                  .width(18)
                  .height(18)
                  .color(Theme.accent)
                Text(this.model.snapshotsNote)
                  .fontSize(13)
                  .fontColor(Theme.secondary)
              }
              .width('100%')
              .alignItems(VerticalAlign.Center)
              .margin({ top: 10 })
            } else if (this.model.snapshotsNote.length > 0) {
              Text(this.model.snapshotsNote)
                .fontSize(13)
                .fontColor(Theme.error)
                .margin({ top: 10 })
            }
          }

          ForEach(this.model.snapshots, (snapshot: SnapshotInfo) => {
            ProductCard() {
              Row({ space: 8 }) {
                Column({ space: 2 }) {
                  Text(snapshot.name)
                    .fontSize(16)
                    .fontColor(Theme.text)
                    .maxLines(1)
                    .textOverflow({ overflow: TextOverflow.Ellipsis })
                  Text(`${snapshotSpace(snapshot.size)} · ${snapshotTime(snapshot.created)}`)
                    .fontSize(13)
                    .fontColor(Theme.secondary)
                }
                .alignItems(HorizontalAlign.Start)
                .layoutWeight(1)
              }
              .width('100%')
              .alignItems(VerticalAlign.Center)

              if (this.renamingId === snapshot.id) {
                Row({ space: 8 }) {
                  TextInput({ text: this.renameText })
                    .layoutWeight(1)
                    .height(36)
                    .fontSize(14)
                    .fontColor(Theme.text)
                    .backgroundColor(Theme.raised)
                    .borderRadius(8)
                    .maxLength(100)
                    .onChange((value: string) => {
                      this.renameText = value;
                    })
                  SmallButton({
                    label: '保存',
                    available: !this.model.snapshotsBusy,
                    onTap: () => {
                      this.model.renameSnapshot(snapshot.id, this.renameText);
                      this.renamingId = '';
                    },
                  })
                  SmallButton({
                    label: '取消',
                    onTap: () => {
                      this.renamingId = '';
                    },
                  })
                }
                .width('100%')
                .alignItems(VerticalAlign.Center)
                .margin({ top: 12 })
              } else {
                Row({ space: 8 }) {
                  Blank()
                  SmallButton({
                    label: '恢复',
                    available: !this.model.snapshotsBusy && this.model.phase === Phase.Home,
                    onTap: () => this.askRestore(snapshot),
                  })
                  SmallButton({
                    label: '改名',
                    available: !this.model.snapshotsBusy,
                    onTap: () => {
                      this.renamingId = snapshot.id;
                      this.renameText = snapshot.name;
                    },
                  })
                  SmallButton({
                    label: '删除',
                    destructive: true,
                    available: !this.model.snapshotsBusy,
                    onTap: () => this.askDelete(snapshot),
                  })
                }
                .width('100%')
                .alignItems(VerticalAlign.Center)
                .margin({ top: 12 })
              }
            }
          }, (snapshot: SnapshotInfo) => `${snapshot.id}/${snapshot.name}`)

          if (this.model.snapshots.length === 0) {
            Text('快照保存 Android 的数据盘。恢复快照后，数据盘回到创建快照时的状态。')
              .fontSize(12)
              .fontColor(Theme.secondary)
              .padding({ left: 4, right: 4 })
          }
        }
        .width('100%')
        .alignItems(HorizontalAlign.Start)
        .padding({ top: 8, bottom: 28 })
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.Top)
      .scrollBar(BarState.Off)

      if (!this.model.snapshotsBusy && this.model.snapshotTakeProblem().length > 0) {
        Text(this.model.snapshotTakeProblem())
          .fontSize(12)
          .fontColor(Theme.secondary)
          .width('100%')
          .padding({ left: 4, right: 4 })
          .margin({ top: 6, bottom: 8 })
      }
      ProductButton({
        label: '创建快照',
        available: !this.model.snapshotsBusy && this.model.snapshotTakeProblem().length === 0,
        onTap: () => {
          this.newName = '';
          this.naming = true;
        },
      })
      .width('100%')
      .margin({ top: 10, bottom: 16 })
      }
      .width('100%')
      .height('100%')
      .padding({ left: 20, right: 20, top: 4 })

      if (this.naming) {
        Column()
          .width('100%')
          .height('100%')
          .backgroundColor('#99000000')
          .onClick(() => {
            this.naming = false;
          })
        this.takeCard()
      }
    }
    .width('100%')
    .height('100%')
  }

  @Builder
  takeCard() {
    Column({ space: 12 }) {
      Text('创建快照')
        .fontSize(18)
        .fontWeight(FontWeight.Medium)
        .fontColor(Theme.text)
      Text('快照会完整复制数据盘，占用与数据盘相同的空间。')
        .fontSize(13)
        .fontColor(Theme.secondary)
      TextInput({ placeholder: '名字（可选）', text: this.newName })
        .height(40)
        .fontSize(14)
        .fontColor(Theme.text)
        .backgroundColor(Theme.raised)
        .borderRadius(8)
        .maxLength(100)
        .onChange((value: string) => {
          this.newName = value;
        })
      Row({ space: 10 }) {
        Blank()
        SmallButton({
          label: '取消',
          onTap: () => {
            this.naming = false;
          },
        })
        SmallButton({
          label: '创建',
          available: !this.model.snapshotsBusy,
          onTap: () => {
            this.naming = false;
            this.model.takeSnapshot(this.newName);
          },
        })
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)
    }
    .width('70%')
    .constraintSize({ maxWidth: 520, minWidth: 320 })
    .padding(20)
    .backgroundColor(Theme.surface)
    .borderRadius(20)
    .border({ width: 1, color: Theme.border })
    .shadow({ radius: 24, color: '#99000000', offsetX: 0, offsetY: 8 })
  }

  private askRestore(snapshot: SnapshotInfo): void {
    AlertDialog.show({
      title: '恢复快照？',
      message: `恢复“${snapshot.name}”会覆盖 Android 的数据盘，使其回到创建快照时的状态。`,
      autoCancel: true,
      primaryButton: {
        value: '取消',
        action: () => {},
      },
      secondaryButton: {
        value: '恢复',
        fontColor: Theme.accent,
        action: () => {
          this.model.restoreSnapshot(snapshot.id);
        },
      },
    });
  }

  private askDelete(snapshot: SnapshotInfo): void {
    AlertDialog.show({
      title: '删除快照？',
      message: `删除“${snapshot.name}”会释放 ${snapshotSpace(snapshot.size)}，此操作不可撤回。`,
      autoCancel: true,
      primaryButton: {
        value: '取消',
        action: () => {},
      },
      secondaryButton: {
        value: '删除',
        fontColor: Theme.error,
        action: () => {
          this.model.deleteSnapshot(snapshot.id);
        },
      },
    });
  }
}
