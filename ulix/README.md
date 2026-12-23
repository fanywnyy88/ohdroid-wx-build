# Ulix

Ulix 在 HarmonyOS 上运行无 JIT 的 User Mode Linux。包名为 `app.hackeris.ulix`，HAP 声明 `phone`、`tablet` 和 `2in1`。UML 在 App 进程内的专用 `uml-launcher` 线程运行。

应用只有一个入口：打开后显示「正在启动Linux桌面」，guest 从磁盘的第一个 GPT 分区直接引导，Xorg 通过 Virtio-GPU KMS 向 HarmonyOS 原生窗口呈现。Xfce 和 Mesa 在构建 rootfs 时装入磁盘，设备启动不需要网络，直接进入桌面；镜像里没有安装器。

| 项目 | 内容 |
| --- | --- |
| 发行版 | Debian 13（trixie）arm64 |
| 桌面 | Xorg + Xfce |
| 根文件系统 | 磁盘第一个 GPT 分区（ext4），无 initramfs |
| 执行后端 | AArch64 gadget（默认，无 JIT） |
| 图形 | Virgl/OpenGL，Venus/Vulkan |

`ulix/` 只构建这一套桌面，不带其它发行版或 initramfs 的构建路径。

## 界面和输入

启动期覆盖一层开机画面：应用图标、转圈和「正在启动Linux桌面」。这层提示一直盖到桌面出现：Xorg 的首帧是黑色根窗口，不能作为撤下提示的依据；guest 里 xfce4-session 的自动启动项 `ulix-desktop-ready` 轮询 X 窗口树，等 xfce4-panel 和 xfdesktop 的窗口都在了才向控制台打印 `ULIX_XFCE_READY`，应用收到后提示淡出（300 ms），画面随后接收触摸、鼠标、滚轮和键盘输入。首帧之后 120 s 内没有收到标记时应用也会撤下提示，桌面布局特殊的会话不会被一直盖住。

guest 里桌面由 `ulix-desktop.service` 启动：服务以 `/dev/hvc0` 为输出，标记（`ULIX_GUEST_READY`、`ULIX_XFCE_STARTING`、`ULIX_XFCE_READY`、`ULIX_XFCE_START_FAILED`、`ULIX_XFCE_ENDED`）和 Xorg 日志由此进入宿主的诊断日志；基础 rootfs 的串口 getty 被屏蔽，没有登录提示符。有效 DPI 以 `ulix.dpi=N` 放在内核命令行上，`ulix-desktop` 在 xfconfd 启动前把它写进用户通道目录里自己负责的属性（Xft/DPI、Gdk/WindowScalingFactor、Gdk/UnscaledDPI、光标主题与大小、xfwm4 主题、桌面图标、面板尺寸），DPI 没变时整段跳过，用户的主题和布局保留。`ulix-session` 把会话交给 `user` 后直接 `exec xfce4-session`，不经过 startxfce4 的 xinitrc。

桌面就绪后右下角有半透明悬浮工具球，点开是横向工具条：触控板、虚拟键盘、设置和收起。工具条可拖动，位置和开关状态会保存。设置面板有触控板速度、CPU 核心数、内存、桌面缩放、强制全屏和端口映射入口，并提供重启桌面、重置 Linux 和诊断日志。虚拟键盘按 OHOS 键码发送，和物理键盘走同一条输入通道；布局采用错位的标准 QWERTY 主键区（数字行、QWERTY、ASDF、ZXCV、空格与方向键），键帽和间距按触摸操作放大，Shift 在发送一个键后自动释放，Ctrl 和 Alt 保持锁存。失败时应用显示恢复卡片，可重试或查看 guest 控制台日志。

重置 Linux 需要确认。会话退出后，Ulix 在同一磁盘锁下清除 guest 磁盘和未完成的解压文件，再从随包镜像启动 Debian。Linux 磁盘中的程序和文件会永久删除，共享下载目录、应用设置和端口映射会保留。

触摸分两种模式。直触把手指位置映射到 guest 像素，轻点左键、长按右键、拖动移动、双指滚动。触控板维护宿主侧的 guest 光标，单指移动光标，轻点左键、长按右键、双击后移动拖动、双指滚动、双指静止抬起右键；物理鼠标始终按相对移动处理。虚拟键盘和触控板可以同时使用：键盘层只接收自己区域的触摸，桌面其余区域照常按触控板处理。

全屏时桌面避让屏幕圆角。页面覆盖整块屏幕时，宿主读取 `display.getRoundedCorner()` 的圆心和半径，Xfce 桌面分辨率在水平方向收窄左右圆角的内缩量、保持整屏高度，画面按左右内缩量之差居中偏移；收窄后的矩形完全落在圆角可见区域内，底部面板和窗口不会被圆角切掉。窗口模式或强制全屏下不避让。设置里的「强制全屏」关闭避让，桌面按整块屏幕渲染，适合圆角不明显的设备或需要边到边显示时使用，切换后重启桌面生效。

桌面缩放沿用 Sandbox 的 DPI 模型。宿主读取 `densityDPI`，非 PC 设备取 `densityDPI / 2`、2in1 取 168 作为基准，再乘设置里的用户缩放得到有效 DPI `D`；guest 以屏幕原生分辨率运行，`D` 以 `ulix.dpi=D` 进入内核命令行。`ulix-desktop` 在 xfconfd 启动前把整套缩放写进通道文件：Xorg 和 Xft 使用 `D`，GTK 窗口缩放取 `S = round(D / 96)`，`Gdk/UnscaledDPI = D / S`，面板和桌面图标的逻辑尺寸按 `基值 × D / (96 × S)` 计算（面板的基值来自镜像自带的 `/etc/xdg/xfce4/panel/default.xml`），光标按 `28 × D / 96` 取物理尺寸。光标主题名空时回退 Adwaita；`ulix-session` 导出 `XCURSOR_THEME`/`XCURSOR_SIZE` 并合并 Xcursor 资源。镜像把 Adwaita 的 `left_ptr_watch` 及两个旧式位图哈希名映射到多尺寸 `progress` 动画，xfwm4 的加载光标因此也跟随 DPI，而不是固定在 32px 位图。修改桌面缩放后点“重启桌面”生效。

磁盘种子包含 Xfce 会话、面板、设置、Thunar、终端、Mousepad、Ristretto、电源管理、通知、Adwaita/hicolor 图标主题、librsvg SVG 图标加载器、Noto CJK/文泉驿中文字体、Debian 软件包自带的中文翻译、清华 Debian 镜像和 Debian 官方安全更新源和桌面集成工具。默认用户为 `user`（密码 `user`）；桌面会话以 `user` 运行，Xorg 保持 root，`user` 通过免密码 sudo 管理软件和系统；系统语言为 `zh_CN.UTF-8`，时区为 `Asia/Shanghai`。构建时刷新 hicolor 图标缓存和 desktop 数据库，菜单条目（包括设置管理器）才会带上图标。会话使用 Adwaita 48，它的全彩图标在 `adwaita-icon-theme-legacy` 包的 `AdwaitaLegacy` 主题里，菜单分类（设置、附件等）和设置管理器的图标都来自这个包；构建用 `--no-install-recommends`，包清单里要显式列出。`check-desktop-install.sh` 断言每个菜单分类的图标在镜像里有文件。

「端口映射」把宿主监听端口转发到 guest 的 TCP/UDP 服务，映射在下次启动生效；格式和限制见[宿主端口映射](../docs/ohos-shell-port.md#宿主端口映射)。

桌面复用同一份内核和 worker。磁盘预装 Debian Mesa 图形包，桌面启动器按 Virgl 协商结果为 Xorg 选择 glamor 配置。OpenGL 和 OpenGL ES 使用 Virgl，Vulkan 使用 Venus。

xfwm4 预置关闭合成与 vsync 探测（`guest/xfwm4.xml`）。xfwm4 的合成器默认先建 GLX 上下文，再对照渲染器黑名单；virgl 在名单上，这次上下文创建只换来一次回退，关闭后每帧也少一次全屏合成。Xfce 通道种子（`xfce4-desktop.xml`、`xsettings.xml`、`xfwm4.xml`，DPI 相关属性带 96 DPI 占位值）由 `ulix-desktop` 写入用户的通道目录，标记文件记录种子摘要，种子变化时重新写入并重新应用 DPI，其余启动保留用户修改。

## 构建

准备依照补丁清单重放的 Linux 源码树、固定 Kernarium checkout、HarmonyOS NDK 和签名配置。磁盘构建在可联网的 arm64 Linux 主机执行，需要 root 或无交互 sudo，以及 Bash、curl、wget、gpgv、Perl、binutils、xz、util-linux、e2fsprogs、systemd 工具和 Python 3。 [维护与构建](../docs/maintenance.md)

启动脚本、软件源、Xfce 包清单与 Xorg 配置由 [Ulix rootfs 资产](guest/) 维护。`ulix/scripts/build-guest-disk.sh` 校验输入并生成 GPT/ext4 镜像；`ulix/scripts/stage.sh` 把内核、gadget worker 和磁盘种子装配成 HAP 工程；`ulix/scripts/build-desktop.sh` 串起整条链。

### 内核

```bash
work="$PWD/ulix/build"
ndk="$DEVECO_SDK_HOME/default/openharmony/native"
linux=/path/to/replayed/ohos-linux
bash kernel/mainline-6.18/build-disk-kernel.sh "$linux" "$ndk" "$work/kernel" ulix/kernel/desktop.tsv
```

内核产物为 `$work/kernel/vmlinux`、`.config` 和 `$work/kernel/vmlinux.contract`，三者放在同一目录；worker 构建按契约核对内核和配置的 SHA-256。`ulix/kernel/desktop.tsv` 默认启用 SMP 和 hostfs，worker 按 `-DUML_OHOS_SMP_KERNEL=ON -DUML_OHOS_SMP_CPUS=2` 构建，并从契约的 `hostfs` 能力位决定是否编译 hostfs 槽位。

### gadget worker

```bash
kernarium="$PWD/.temp/Kernarium"
graphics="$PWD/ulix/build/graphics"
network="$PWD/ulix/build/network"
bash runtime/kernarium/build-network-deps.sh "$kernarium" "$ndk" "$network"
bash runtime/display/virgl-deps/build-virgl-deps.sh --venus --vrend-chain "$kernarium" "$ndk" "$graphics"
bash ulix/scripts/build-gadget-worker.sh "$kernarium" "$ndk" "$work/worker-gadget" \
  "$work/kernel/vmlinux.contract" "$graphics/prefix" "$network/prefix"
```

脚本从固定 Kernarium 重新准备源码，拒绝带 JIT 引擎标记的 worker，并核对内核导入摘要和 launch contract。virgl prefix 的 `renderer-contract.txt` 要与当前清单和本地补丁一致，清单或补丁变更后先用 `build-virgl-deps.sh` 重建 `$graphics`。产物为 `$work/worker-gadget/worker/libuml_shell_worker.so`。

### Debian 磁盘

```bash
bash ulix/scripts/build-guest-disk.sh "$work/debian-disk"
```

脚本校验 `debootstrap` 和 Debian 归档密钥环的 SHA-256，然后从 [清华 Debian 镜像](guest/debian-build.sources) 引导 arm64 `minbase`，并由 APT 安装 [桌面包清单](guest/debian-desktop.packages)。XIM 桥在 guest rootfs 内用目标发行版工具链构建，`UML_X11_IME` 可提供外部产物。构建跟随 trixie 当前归档，`debian-packages.tsv` 记录本次实际包版本；镜像内的 [日常 APT 源](guest/debian.sources) 跟随 trixie 更新。

产物为 `$work/debian-disk/ulix-debian.img.gz`。磁盘容量为 128 GiB，采用稀疏 GPT/ext4，内核直接挂载 `/dev/ubda1`。首次启动从压缩的稀疏镜像创建 `ulix-debian.img`，空闲区不需要解压或写入宿主存储。系统用 systemd 启动 HVC 上的 `ulix-desktop.service`，并预装 Xfce、Mesa、PipeWire 和中文字体。

首次启动新版 Ulix 时，现有 4 GiB 磁盘原地扩展到 128 GiB。宿主先扩展 GPT 分区，Debian 启动时再通过 systemd 在线扩展 ext4，保留原来的文件和软件。

### 共享文件夹

DOWNLOAD 模式授权的是设备 `Download/app.hackeris.ulix/`，不是整个 Download 根目录。应用进程的原生系统调用打不开这个路径，只能通过 DOWNLOAD 模式的 `DocumentViewPicker` 静默取得授权（无弹窗）；`fileIo` 把授权 URI 打开为本进程的目录描述符，随 `start()` 传给 worker，成为 hostfs 槽位 0。URI 持久化在首选项里，后续启动直接恢复。内核 profile 带 `feature hostfs`，`stage.sh` 要求内核契约含 `hostfs=1`。磁盘的 fstab 把槽位 0 挂到 `/home/user/Download`（`hostfs=0,uid=1000,gid=1000,nodev,nosuid,nofail`）。`/mnt/shared/Download` 是指向该挂载点的符号链接，登录会话再向 Thunar 书签写入 `file:///mnt/shared`，侧栏显示为“共享文件夹”。宿主未取得授权时桌面照常启动，书签打开本地空目录，挂载状态只在 hilog 中。

### 装配和签名

```bash
bash ulix/scripts/stage.sh "$work/stage" "$work/kernel/vmlinux" \
  "$work/worker-gadget/worker/libuml_shell_worker.so" "$work/debian-disk/ulix-debian.img.gz"
export DEVECO_SDK_HOME="$DEVECO_HOME/sdk" HVIGORW="$DEVECO_HOME/bin/hvigorw"
(cd "$work/stage/ulix" && "$DEVECO_HOME/bin/ohpm" install)
node tools/build-signed.js "$work/stage/ulix" "$PWD/ulix/.local/agc-signing.json"
```

一键重跑整条链：

```bash
bash ulix/scripts/build-desktop.sh "$work" "$kernarium" "$ndk" \
  "$work/kernel/vmlinux" "$work/kernel/vmlinux.contract" "$graphics/prefix" "$network/prefix" \
  "$PWD/ulix/.local/agc-signing.json"
```

构建过程校验 Debian 引导工具及密钥环的 SHA-256、内核宿主符号和 ELF 装载段，并断言 HAP 带有磁盘种子。staging 记录当前 Git 提交和输入产物的哈希。签名包位于 staging 项目的 `entry/build/default/outputs/default/entry-default-signed.hap`。

`ulix/scripts/stage.sh` 默认归档 HEAD；迭代未提交改动时设 `ULIX_STAGE_SOURCE=tree`。`ULIX_SKIP_WORKER=1` 和 `ULIX_SKIP_DISK=1` 可复用已有的 worker 和磁盘。

## 构建机验收

`check-desktop-install.sh` 使用实际磁盘镜像的临时副本：把根文件系统导出到临时目录，在 chroot 里核对 Debian 发行版、桌面及驱动包、会话程序、`ulix-desktop.service` 的启用、串口 getty 的屏蔽、自动启动项和单元文件能否通过 `systemd-analyze verify`，并导出本次镜像的软件包版本。

```bash
bash ulix/tests/check-desktop-install.sh "$work/debian-disk/ulix-debian.img" "$work/debian-check"
bash runtime/virtio/tests/check.sh "$work/source" "$work/virtio-check"
```

真机验收检查启动提示、首次安装、DRM/KMS 首帧、窗口缩放、键鼠和虚拟键盘输入、切到后台后的恢复，以及已安装桌面的再次启动。
