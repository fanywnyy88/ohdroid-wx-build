// SPDX-License-Identifier: GPL-2.0-or-later
// What runs inside the package and under it. Kept short: the version, the
// runtime revision, the guest release, the execution engine and where the
// upstream sources come from.
import { SessionModel } from '../model/SessionModel';
import { ProductCard, RowDivider, SectionLabel, SmallButton, Theme, ValueRow } from './ProductUI';

@Component
export struct AboutSheet {
  @ObjectLink model: SessionModel;
  onDone: () => void = () => {};

  build() {
    Column() {
      Row() {
        Text('关于')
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
          SectionLabel({ label: 'Ohdroid' })
          ProductCard() {
            ValueRow({ title: '版本', value: this.model.appVersion })
            RowDivider()
            ValueRow({ title: '运行时', detail: 'Kernarium 1.3 · andarium-1.3 · cd78628' })
            RowDivider()
            ValueRow({ title: '客户机系统', detail: 'LineageOS 24 r39 · Android 17 · arm64 · 4 KiB 页' })
            RowDivider()
            ValueRow({ title: '执行方式', detail: 'AArch64 gadget · 无 JIT' })
            RowDivider()
            ValueRow({ title: '许可', value: 'GPL-2.0-or-later' })
            RowDivider()
            ValueRow({ title: '开源来源', detail: '本项目（GPL-2.0-or-later）· gitcode.com/realhackeris/uml-ohos\nKernarium（GPL-2.0）· github.com/imxieyi/Kernarium\nLinux 内核（GPL-2.0）· kernel.org\nLineageOS · lineageos.org\nMagisk（GPL-3.0）· github.com/topjohnwu/Magisk · v31.1' })
          }

          Text('Ohdroid 在 HarmonyOS 上通过 User Mode Linux 运行 Android。')
            .fontSize(12)
            .fontColor(Theme.secondary)
            .padding({ left: 4, right: 4 })
        }
        .width('100%')
        .padding({ top: 8, bottom: 28 })
      }
      .layoutWeight(1)
      .width('100%')
      .scrollBar(BarState.Off)
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 4 })
  }
}
