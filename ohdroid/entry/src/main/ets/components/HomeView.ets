// SPDX-License-Identifier: GPL-2.0-or-later
import { DeviceCapability, SessionModel } from '../model/SessionModel';
import {
  NoticeCard, PageTitle, ProductButton, ProductCard, RowDivider, SectionLabel, SmallButton, Theme, ValueRow,
} from './ProductUI';

@Component
export struct HomeView {
  @ObjectLink model: SessionModel;
  // The editors bump this when saving so Home reads the new summaries.
  @Prop revision: number = 0;
  onStart: () => void = () => {};
  onEditProcessorMemory: () => void = () => {};
  onEditInterfaceSize: () => void = () => {};
  onEditStorage: () => void = () => {};
  onSnapshots: () => void = () => {};
  onAbout: () => void = () => {};
  onErase: () => void = () => {};

  build() {
    Column({ space: 16 }) {
      Column() {
        PageTitle({
          title: 'Ohdroid',
          subtitle: 'LineageOS 24 · Android 17',
          action: '关于',
          onAction: this.onAbout,
        })
      }
      .width('100%')
      .constraintSize({ maxWidth: 960 })

      Scroll() {
        GridRow({
          columns: 12,
          gutter: { x: 20, y: 20 },
          breakpoints: { value: ['840vp'], reference: BreakpointsReference.ComponentSize },
        }) {
          GridCol({ span: { xs: 12, sm: 7 } }) {
            Column({ space: 12 }) {
              if (this.model.lowSpaceNotice().length > 0) {
                NoticeCard({
                  title: '空间不足',
                  text: this.model.lowSpaceNotice(),
                })
              }
              if (this.model.snapshotNotice.length > 0) {
                NoticeCard({
                  title: '快照已恢复',
                  text: this.model.snapshotNotice,
                  showClose: true,
                  onClose: () => this.model.dismissSnapshotNotice(),
                })
              }
              this.deviceCard()
            }
            .width('100%')
          }
          GridCol({ span: { xs: 12, sm: 5 } }) {
            Column({ space: 16 }) {
              this.capabilities()
              ProductCard() {
                ValueRow({
                  title: '擦除虚拟设备',
                  detail: '删除系统盘、数据盘和快照',
                  danger: true,
                  onTap: this.onErase,
                })
              }
            }
            .width('100%')
          }
        }
        .width('100%')
      }
      .layoutWeight(1)
      .width('100%')
      .constraintSize({ maxWidth: 960 })
      .align(Alignment.Top)
      .scrollBar(BarState.Off)

      Column() {
        ProductButton({
          label: '启动 Android',
          primary: true,
          onTap: this.onStart,
        })
      }
      .width('100%')
      .constraintSize({ maxWidth: 680 })
    }
    .width('100%')
    .height('100%')
    .padding({ left: Theme.pagePadding, right: Theme.pagePadding, top: 16, bottom: 20 })
    .backgroundColor(Theme.background)
  }

  @Builder
  private deviceCard() {
    Column() {
      SectionLabel({ label: '虚拟设备' })
      ProductCard() {
        ValueRow({
          title: '处理器与内存',
          detail: `${this.model.vcpus} vCPU · ${this.model.memoryGiB} GiB`,
          buttonLabel: '编辑',
          onButton: this.onEditProcessorMemory,
        })
        RowDivider()
        ValueRow({
          title: '界面大小',
          detail: this.model.interfaceSizeSummary(),
          buttonLabel: '更改',
          onButton: this.onEditInterfaceSize,
        })
        RowDivider()
        ValueRow({
          title: '存储',
          detail: this.model.storageSummary(),
          buttonLabel: '调整大小',
          onButton: this.onEditStorage,
        })
        // The usage bar and a pending resize sit under the row; the row has no
        // padding of its own, so this block carries the space around itself.
        if ((this.model.dataUsedBytes >= 0 && this.model.dataCapacityGiB > 0) ||
            this.model.plannedGrowth().length > 0) {
          Column({ space: 12 }) {
            if (this.model.dataUsedBytes >= 0 && this.model.dataCapacityGiB > 0) {
              Progress({ value: this.model.storageUsagePercent(), total: 100, type: ProgressType.Linear })
                .width('100%')
                .color(Theme.accent)
                .backgroundColor(Theme.raised)
                .style({ strokeWidth: 6 })
            }
            if (this.model.plannedGrowth().length > 0) {
              Text(this.model.plannedGrowth())
                .fontSize(13)
                .fontColor(Theme.accent)
            }
          }
          .width('100%')
          .alignItems(HorizontalAlign.Start)
          .margin({ top: 12, bottom: 12 })
        }
        RowDivider()
        ValueRow({
          title: '快照',
          detail: this.model.snapshotSummary(),
          buttonLabel: '管理',
          onButton: this.onSnapshots,
        })
      }
    }
    .width('100%')
    .alignItems(HorizontalAlign.Start)
  }

  @Builder
  private capabilities() {
    Column() {
      SectionLabel({ label: '设备能力' })
      ProductCard() {
        CapabilitySwitch({
          title: '位置',
          detail: this.model.locationNote || '把设备的位置提供给 Android 应用',
          isOn: this.model.locationOn,
          available: !this.model.devicePermissionBusy,
          permissionNeeded: this.model.locationOn && !this.model.locationPermissionGranted,
          onChange: (on: boolean) => this.model.setDeviceCapability(DeviceCapability.Location, on),
          onAuthorize: () => { this.model.requestDevicePermission(DeviceCapability.Location, true); },
        })
        RowDivider({ spaced: false })
        CapabilitySwitch({
          title: '麦克风',
          detail: '让 Android 应用使用本机麦克风，下次启动生效',
          isOn: this.model.microphoneOn,
          available: !this.model.devicePermissionBusy,
          permissionNeeded: this.model.microphoneOn && !this.model.microphonePermissionGranted,
          onChange: (on: boolean) => this.model.setDeviceCapability(DeviceCapability.Microphone, on),
          onAuthorize: () => { this.model.requestDevicePermission(DeviceCapability.Microphone, true); },
        })
        RowDivider({ spaced: false })
        CapabilitySwitch({
          title: '相机',
          detail: '让 Android 应用使用本机相机，下次启动生效',
          isOn: this.model.cameraOn,
          available: !this.model.devicePermissionBusy,
          permissionNeeded: this.model.cameraOn && !this.model.cameraPermissionGranted,
          onChange: (on: boolean) => this.model.setDeviceCapability(DeviceCapability.Camera, on),
          onAuthorize: () => { this.model.requestDevicePermission(DeviceCapability.Camera, true); },
        })
        RowDivider({ spaced: false })
        CapabilitySwitch({
          title: '低功耗蓝牙',
          detail: '供无需配对的设备使用，下次启动生效',
          isOn: this.model.bluetoothOn,
          available: !this.model.devicePermissionBusy,
          permissionNeeded: this.model.bluetoothOn && !this.model.bluetoothPermissionGranted,
          onChange: (on: boolean) => this.model.setDeviceCapability(DeviceCapability.Bluetooth, on),
          onAuthorize: () => { this.model.requestDevicePermission(DeviceCapability.Bluetooth, true); },
        })
        if (this.model.hapticsAvailable) {
          RowDivider({ spaced: false })
          CapabilitySwitch({
            title: '振动',
            detail: '在本机播放 Android 的振动反馈',
            isOn: this.model.hapticsOn,
            onChange: (on: boolean) => { this.model.setHaptics(on); },
          })
        }
      }
    }
    .width('100%')
    .alignItems(HorizontalAlign.Start)
  }
}

@Component
struct CapabilitySwitch {
  title: string = '';
  @Prop detail: string = '';
  @Prop isOn: boolean = false;
  @Prop available: boolean = true;
  @Prop permissionNeeded: boolean = false;
  onAuthorize: () => void = () => {};
  onChange: (on: boolean) => void = () => {};

  build() {
    Column() {
      Row({ space: 16 }) {
        Column({ space: 5 }) {
          Text(this.title)
            .fontSize(Theme.rowTitleSize)
            .fontColor(Theme.text)
          Text(this.permissionNeeded ? '尚未获系统授权' : this.detail)
            .fontSize(Theme.rowDetailSize)
            .fontColor(Theme.secondary)
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        Toggle({ type: ToggleType.Switch, isOn: this.isOn })
          .width(52)
          .height(32)
          .responseRegion({ x: -2, y: -6, width: 56, height: 44 })
          .selectedColor(Theme.accent)
          .enabled(this.available)
          .accessibilityText(this.title)
          .onChange((on: boolean) => this.onChange(on))
      }
      .width('100%')
      .constraintSize({ minHeight: 80 })
      .padding({ top: 16, bottom: 16 })
      if (this.permissionNeeded && this.available) {
        SmallButton({ label: `授予${this.title}权限`, onTap: this.onAuthorize })
          .margin({ bottom: 14 })
      }
    }
    .width('100%')
    .alignItems(HorizontalAlign.Start)
  }
}
