# 鸿运

鸿运是面向 HarmonyOS 的独立宿主应用，包名为 `app.hackeris.hongyun`。应用面向 PC 和平板，同时允许在手机上调试。项目沿用 Ohdroid 的 Hvigor 布局、共享 N-API 和 AArch64 UML gadget worker，提供客体启动和关机、串口控制台、2D 显示及键鼠入口。

| 目录 | 内容 |
| --- | --- |
| `AppScope/`、`entry/` | 宿主 HAP 的应用身份、页面和原生入口 |
| `guest/openharmony/` | OpenHarmony 7.0 `arm64_virt / 2in1` 发布包摘要和挂载表 |
| `guest/tests/` | 普通 arm64 Linux 下的 Binder/AccessToken 双进程探针 |
| `kernel/` | Linux 6.18.60 原生 arm64 探针配置、鸿运 UML 配置和共用 IPC 补丁 |
| `scripts/` | 客体介质生成和宿主 HAP 装配 |

## 介质与装配

构建需要固定版本的 Kernarium、OpenHarmony QEMU 发布包，以及本机的 HarmonyOS SDK、`ohpm` 和 `hvigorw`。内核构建机依赖见仓库维护指南。Git 记录源码和补丁，下载介质、构建输出和设备签名配置使用本机目录。 [维护与构建指南](../docs/maintenance.md)

从 `v20261114` 发布包生成 gzip ramdisk、只读 GPT 系统盘和可写 GPT 状态盘种子。生成脚本把挂载表写入 vendor 分区，并从同一份挂载表生成 early init 参数。只读盘约 2.5 GiB，随 HAP 一起打包，首次启动时复制到应用文件目录。会话使用 4 vCPU、4 GiB 内存和 800×500 的初始显示尺寸。 [OpenHarmony QEMU 发布包](https://github.com/harmony-contrib/ohos-qemu/releases/tag/v20261114)

系统盘设置 `persist.appspawn.preload = false`。UML 真机启动时，Ark VM 的预加载占用了 AppSpawn 处理首次 SceneBoard 请求的时间窗口。关闭预加载后，AppSpawn 成功创建 SceneBoard 进程，客体发出 `bootevent.launcher.ready`。

真机桌面验收使用本地存储模式和发布版 Composer。按下面的命令生成同一套介质。

```bash
work="$PWD/.build/hongyun"
mkdir -p "$work"
bash hongyun/scripts/prepare-media.sh /path/to/openharmony-qemu-arm64-arm64_virt-2in1.tar.gz "$work/media" --local-storage
```

首次构建时，从仓库根目录准备锁定的 Kernarium。已有同一版本检出时直接使用现有目录。

```bash
kernarium="$PWD/.temp/Kernarium"
kernarium_revision=$(cat kernel/mainline-6.18/kernarium.rev)
git init "$kernarium"
git -C "$kernarium" fetch --depth=1 https://github.com/imxieyi/Kernarium "$kernarium_revision"
git -C "$kernarium" checkout --detach FETCH_HEAD
```

鸿运在该基线上重放共享 OHOS 补丁和鸿运的 IPC、客体兼容补丁。`kernel/first-stage.tsv` 锁定重放结果，Kbuild 会核对源码树和配置。

```bash
ndk=/path/to/openharmony/native
kernel_work="$PWD/.build/kernel/mainline-6.18/$kernarium_revision"
bash kernel/mainline-6.18/prepare-source.sh "$kernarium"
git -C "$kernel_work/linux" worktree add --detach "$work/linux" codex/linux-6.18-darwin
patch_tool="$kernarium/scripts/patch_series.py"
shared=kernel/mainline-6.18/ohos-patches
profile=hongyun/kernel/first-stage.tsv
python3 -B "$patch_tool" apply --repo "$work/linux" --series-dir "$shared" \
  --expect-tree "$(python3 -B "$patch_tool" recorded-tree --series-dir "$shared")"
python3 -B "$patch_tool" apply --repo "$work/linux" --series-dir hongyun/kernel/native-ipc \
  --series-dir hongyun/kernel/uml-compat \
  --expect-tree "$(awk '$1 == "source-tree" {print $2}' "$profile")"
bash kernel/mainline-6.18/build-disk-kernel.sh "$work/linux" "$ndk" "$work/kernel" "$profile"
bash runtime/kernarium/build-network-deps.sh "$kernarium" "$ndk" "$work/network-deps"
bash runtime/worker/build-worker.sh "$kernarium" "$ndk" "$work/worker" \
  "$work/kernel/vmlinux.contract" --engine=gadget --renderer=2d --feature=virtio-input \
  --slirp-prefix="$work/network-deps/prefix"
```

将 `DEVECO_SDK_HOME` 指向 HarmonyOS SDK，把 `ohpm` 和 `hvigorw` 放入 `PATH`。从已提交的版本装配时使用 `HONGYUN_STAGE_SOURCE=head`。真机安装前，在本地装配目录的 `hongyun/build-profile.json5` 为 `default` product 绑定自己的调试签名配置和调试设备。

```bash
HONGYUN_STAGE_SOURCE=head bash hongyun/scripts/stage.sh "$work/stage" "$work/kernel/vmlinux" \
  "$work/worker/worker/libuml_shell_worker.so" "$work/media"
cd "$work/stage/hongyun"
ohpm install
hvigorw --mode module -p product=default -p module=entry@default -p buildMode=debug assembleHap --no-daemon
```

单独验证宿主工程可调用 `runtime/frontend/stage-sources.sh --source=tree --stage=EXISTING_DIR hongyun`，然后在装配出的 `hongyun/` 下执行同样的 Hvigor 命令。

## 客体 Linux 接口

`kernel/guest-linux.config` 以发布包附带的 `kernel.config` 为参照，其 SHA-256 为 `fdf38cdcd5fd704ac2279a2a21e407cac2afe7a68c1f18a913379c9e48cdfa45`。配置覆盖 cgroup v1 内存和 freezer、任务计量、ashmem、文件加密与完整性、DRM fbdev、DMA heap、网络管理和 tracefs。OpenHarmony 的关系数据库用 `/dev/ashmem` 分配共享结果，AccessToken 通过它读取已登记的 HAP 令牌。发布内核中以模块交付的相关网络接口在 UML 中选为内建。构建会逐项核对最终 `.config` 的启用值。

完整发行镜像使用 HMDFS。鸿运的 `prepare-media.sh` 可选 `--local-storage`，把系统分区内的 `const.distributed_file_property.enabled` 设为 `false`，使用 StorageDaemon 自带的本地挂载路径。生成的系统盘有独立摘要和对应的安装包。跨设备文件仍需要 HMDFS 的 6.18 移植。 [参考项目的本地挂载适配](https://github.com/AnyHarmonyOSNext/anyhmos_xiaomi_sheng/blob/8095782bddbb9e9a74a4b5aaf9b9aef82c743ebb/runtime/compat/graphics/apply-storage-local-v1.sh)

普通 arm64 6.18.60 的对照启动使用同一个内核和干净状态盘。默认镜像挂载用户 100 的 HMDFS 时报 `ENODEV`，`MountByUser` 返回 `13600721`。本地镜像的 `LocalMount`、`MountByUser` 和 `StartUser` 均成功，随后 appspawn 收到用户解锁挂载参数。云端和跨设备文件目录仍会记录挂载失败。

## 真机启动日志

调试构建把客体串口写到 `HongyunGuest`。`HongyunBoot` 记录系统盘准备、worker 启动、关机与退出。在重启应用或点击「启动 OpenHarmony」之前开启采集。以下两条命令可分别在两个终端持续运行，原始文件包含宿主日志，按标签和关键词的查询在本机完成。

```bash
hdc -t <设备> shell hilog > host-hilog-raw.log
hdc -t <设备> shell 'hilog -t kmsg' > host-kmsg-raw.log
```

真机已经用完整包启动过同一版本的系统盘时，可在 `stage.sh` 最后加 `--reuse-installed-system`，用同一签名覆盖安装调试包。应用按介质摘要定位原系统盘并核对长度，继续使用已有状态盘。首次安装或更换系统盘时使用完整包。

## 普通 arm64 内核探针

使用 Linux 6.18.60 发布源码。归档 SHA-256 为 `3c2f44ef6acc021a7ad444d9a2e6ec1ef488ff09368793d0004a6080f69d621e`。按 `kernel/native-ipc/series.tsv` 的顺序用 `git am` 应用补丁。补丁说明记录了 OpenHarmony Linux 6.6 的来源和参考 commit。 [Linux 6.18.60 发布源码](https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.60.tar.xz)

```bash
linux=/path/to/patched-linux-6.18.60
out="$PWD/.build/hongyun-native-arm64"
cfg="$PWD/hongyun/kernel/native-arm64.config"
make -C "$linux" O="$out" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KCONFIG_ALLCONFIG="$cfg" allnoconfig
make -C "$linux" O="$out" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"$(nproc)" Image
bash hongyun/guest/tests/check-native-ipc.sh "$linux" "$out" "$out/probe" /path/to/stock/Image
```

探针通过时报告 `HONGYUN_ACCESS_TOKEN_PROBE=pass`。它核对令牌的设置、继承和权限拒绝，以及 Binder 的同步事务、单向事务、FD 传递和调用者身份。单向事务的标准 Binder 头中 PID 为 0，OpenHarmony 的 `BINDER_GET_SENDER_INFO` 返回实际提交进程的 PID。末尾可选参数是由原版 6.18.60 构建的 arm64 `Image`，用于复核缺少 `/dev/access_token_id` 时同一探针报 `ENOENT`。

QEMU 上的普通 arm64 6.18.60 已用鸿运介质挂载五个分区，启动 `appspawn`，并观察到 `samgr` 注册系统能力。较长的对照运行发出了 `boot.completed`，RenderService 和 Composer 报告就绪，截取的画面仍为黑屏。发布包自带的 6.6 内核也记录 SPM ioctl 错误。补充的原生 KHDF 原型验证了 `dev_mgr` 和 `hdf_kevent` 注册及打开，屏幕事件转发属于后续适配。

UML profile 与 gadget worker 已通过包内 ELF 检查。签名的鸿运 HAP 在真机使用原状态盘启动 OpenHarmony，验证了用户 100 的挂载、AccessToken 数据库的 HAP 令牌恢复，以及 SceneBoard 的进程启动。修正 Binder 单向事务的发送者 PID 后，RenderService 处理了 SceneBoard 的绘图事务，真机显示 OpenHarmony 的桌面墙纸、应用图标和状态栏。KHDF 原型的 UML 集成与独立测试 HAP 在客体内的安装、进程和 Ability 启动仍待验收。

回归桌面时，从启动前保留原始 HiLog。以鸿运画面中看到墙纸、启动器图标和底部 Dock 为验收条件。真机样本在 worker 开始运行约三分钟后截取，`bootevent.launcher.ready` 只用来跟踪启动阶段。记录验收所用的源码提交、系统盘摘要和签名包摘要，采集后关停客体和鸿运。
