# WineTong 1.0.5 gadget 回归版本

项目的主分支是 `main`。本记录对应手机上验证过的 `app.hackeris.winetong` 调试包，使用 Ubuntu 26.04.1 amd64、WineHQ Wine 11.0、官方 DXVK 2.6.2 和 gadget worker。guest 磁盘为 6 GiB 的稀疏 GPT 磁盘。

手机从空沙箱初始化 Wine 后启动成功，重启引擎也能复用同一块盘。应用库、WineTong 文件页和从应用库打开的 Explorer 已验证任务栏能恢复，点击任务按钮能解除最小化。重置 Wine 后，从桌面会话的 Explorer 启动游戏会继承 WineD3D。该路径仍能复现最小化的游戏 X11 表面压住任务栏。任务栏单击直接置前和游戏切换分辨率时的外框也仍待处理。

## 使用已验收的输入构建 HAP

构建机将手机验收时使用的内核、worker、guest 媒体目录和原签名 HAP 保存在 `.build/winetong/stable/1.0.5-gadget/`。[输入 SHA-256](1.0.5-gadget.sha256)按该目录的相对路径记录。其他机器可把同一组输入恢复到任意目录，并设置 `stable` 为其绝对路径。媒体目录包含压缩磁盘、包清单和用于包断言的 `rootfs/`。签名配置是本机输入。

```bash
# 在仓库根目录执行。签名配置指向已绑定目标设备的调试 profile。
repo="$PWD"
stable="$repo/.build/winetong/stable/1.0.5-gadget"
(
  cd "$stable"
  sha256sum -c "$repo/winetong/repro/1.0.5-gadget.sha256"
)
WINETONG_STAGE_EXECUTION=gadget WINETONG_REQUIRE_DXVK=1 \
  bash winetong/scripts/build-product.sh "$stable/kernel/vmlinux" \
  "$stable/worker/libuml_shell_worker.so" "$stable/media" "$signing_config"
```

输出为 `.build/winetong/product-hap/entry-default-signed.hap`。包断言检查 AArch64 运行库、内核和 worker 启动契约、gadget 权限、磁盘哈希、原版 DXVK 和调试签名。重新签名生成的 HAP 可有不同 SHA-256。`accepted.hap` 始终指向手机上验收过的文件。

## 从源代码重建输入

按 [WineTong 产品构建](../README.md#构建)和[内核维护指南](../../docs/maintenance.md#准备当前内核基线)重放内核并构建依赖。Kernarium 锁定在 `bed988d66df0b767f0b508db6bada10fbda86707`。WineTong 使用 `winetong/kernel/desktop.tsv`，验收内核的源码树为 `41b03057f72b66f80c1d19e75bf5de81c18f3681`，配置和导入清单的 SHA-256 可从保留的 `kernel/vmlinux.contract` 核对。使用 `winetong/scripts/build-worker.sh` 的 `gadget` 参数，renderer 为 Venus。

从同一检出的 `winetong/guest/build-keep-alive.sh` 编译 PE32+ 保活程序，并为基础媒体和产品媒体两步指定 `WINETONG_KEEPALIVE_EXE`。产品媒体使用 [官方 DXVK 哈希](../graphics/dxvk/release-2.6.2.sha256)、从共享 Venus 源码构建的 Ubuntu amd64 ICD、锁定的 Wine add-on 和当前 X11 输入法服务。构建机可按 [X11 输入法构建说明](../../graphics/guest/x11-ime/README.md)生成服务，再通过 `UML_X11_IME` 传给媒体装配脚本。

[验收镜像的软件包清单](1.0.5-gadget-packages.tsv)覆盖 Ubuntu、WineHQ、GStreamer 和已装依赖。手工重新解析 APT 依赖后，用该清单和新生成的 `packages.tsv` 对照版本。需要封装手机验收时的同一份磁盘时，使用上节校验过的归档。
