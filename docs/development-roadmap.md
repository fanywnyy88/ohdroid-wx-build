# HarmonyOS 无 JIT UML 开发路线图

## 基线与对齐范围

当前应用在主进程内用专用原生线程启动 UML。单 vCPU 签名测试已通过 19 项 AArch64 LTP、完整 AArch32 驱动的 319 项复跑及 56 项 x86-64/i386 异常检查。AArch32 首轮 SWP token 交错检查有一次失败。Ubuntu Xfce 已有真机首装和复启记录，Wine 11 已有新建 prefix、复启和双位宽文件读写的记录。 [LTP 回归](compatibility-parity.md#cgroup-与-8-gib-兼容性盘) · [AArch32 完整测试](compatibility-parity.md#无-jit-aarch32) · [Ubuntu Xfce 验收](compatibility-parity.md#linux-兼容性) · [Wine 11 验收](../winetong/README.md#验收)

先对齐四个目标依赖的 UML 基础能力。以固定 Kernarium 版本的 guest 可见行为、内核配置和回归结果为参照，先用独立的 Linux guest 验证内存、系统调用、资源控制、存储、网络和 Virtio，再进入对应产品的集成验收。涉及宿主等待、内存映射、设备 I/O 或生命周期的代码，先核对原有契约，再用 OHOS 的接口实现。内核与 runtime 的桥接 ABI、runtime 与 app 的公开 ABI 分别维护。 [上游内核与设备契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/kernel/common/README.md) · [维护约定](maintenance.md)

Linux guest 以 `kernel/mainline-6.18/kernarium.rev` 为参考版本。Android 单独锁定 r28 系统盘、内核切片和桥接 ABI。目标机为 HarmonyOS arm64，guest 指令由包内预编译、签名的 gadget 执行。新增图形和媒体依赖也须通过无宿主 JIT 的验收。

## 四个里程碑

| 顺序 | 交付 | 主要工作 | 真机通过标准 |
|---|---|---|---|
| **1. arm64 Alpine 和 Ubuntu** | Ulix 的 Alpine Shell、Ubuntu Shell、Alpine Xfce 和 Ubuntu Xfce 四个模式 | 复用 A64 用户态、HVC、磁盘、网络和 Virtio 显示输入。各发行版的桌面从基础镜像按需安装 | 两个 Shell 可交互、联网安装软件包并在重启应用后读回文件。两个 Xfce 均可首次安装并进入桌面，终端、文件管理器、窗口调整、键鼠和前后台恢复通过 |
| **2. x86-64 Ubuntu 上运行 x86-64 Wine** | WineTong 的 Ubuntu amd64 镜像和 Wine 虚拟桌面 | 验证 x86-64 Linux ABI、WoW64 所需的 i386 兼容行为，以及共享显示和输入 | 全新安装和重启都能进入桌面。64 位 Windows 程序可启动 32 位程序并共用文件。另以实际程序验收输入和拖动 |
| **3. arm64 Android** | 以 `1.0b15-release` 的 LineageOS 24 r28 为参考的 guest 系统盘、适配的 OHOS 内核与 worker/HAP | 在已验证的 UML 基础上接通 r28 双盘、系统服务、显示、触控和 ADB。保留 r28 原样复用与 AArch32 兼容路线 | `sys.boot_completed=1`，触控可操作。分别安装运行 arm64-v8a 和 armeabi-v7a 测试应用，重启后读回应用数据 |
| **4. arm64 OpenHarmony** | 在 HarmonyOS 上运行 OpenHarmony guest | 以第 3 项验收后的 Android 移植成果为基础。第 3 项完成后再做源码调研、迁移分析及 POC 规划 | 在第 3 项通过后制定 |

Ulix 的每个发行版各用一份基础镜像，供 Shell 和 Xfce 共用。WineTong 独立构建 Ubuntu amd64 镜像，固定 Ubuntu 26.04.1 和 WineHQ Resolute 仓库的 Wine 11.0 正式版。各构建入口记录镜像输入哈希及实际安装的软件包版本。 [Ulix 产品规划](../ulix/README.md#产品规划) · [WineTong 构建与验收](../winetong/README.md)

## 当前实施批次与结束条件

当前阶段交付 UML 内核兼容性。先对照固定 Kernarium 的 Linux 补丁、Kconfig 和测试预期，在签名 UMLMinimal 的 Linux guest 中验收。按用例区分内核配置、内核代码和宿主接口问题。需要调整 runtime 时，先明确内核依赖的宿主行为和调用链。Ulix、WineTong 和 Android 的整体验收在内核阶段之后排期。每批记录源码提交、产物哈希和逐项结果，后续变更按影响范围复跑。

| 批次 | 已有证据 | 剩余工作与结束条件 |
|---|---|---|
| **A. 验收 UML 内核兼容性** | 两批真机回归和 SMP 差距分析已有记录。8 GiB 诊断盘已真机通过 | 完整 AArch32 套件的 SWP 交错稳定性和 r28 的 v1 `cpuset` 是双 vCPU 实施批次的验收项。复用现有单 vCPU 基线检查后续改动 |
| **B. Ulix 四模式验收** | 两个发行版的 Xfce 按需安装已有构建机验收，Ubuntu Xfce 有真机记录 | 在同一签名产品版本上，分别验证 Alpine 和 Ubuntu Shell 的联网装包、写文件及应用重启后读回。两套 Xfce 均完成首装、再次启动、前后台恢复、窗口调整，并用键鼠操作终端和文件管理器。对每个发行版验证 Shell 和 Xfce 共用数据。四个模式均通过后收尾 |
| **C. WineTong 11.0 验收** | 平板已有 Wine 9 和 Wine 11 启动以及 PE32+/PE32 文件交接记录。手机已有进程内运行的诊断包记录 | 使用批次 A 的基础版本构建签名包。主验收设备连续三轮验证全新 prefix 启动及已有 prefix 重启，每轮均看到任务栏和 `WINETONG_PE32PLUS_PE32_IO_OK`。复验拖动、输入和前后台恢复，手机补一轮同版本验收。保存签名包及首启日志后收尾 |
| **D. Android r28** | 已用发布系统盘挂载只读分区并进入 second-stage init | 分三次验收。先解决 `/metadata`、`/data` 和 r28 的 cgroup 配置，证明双盘首次初始化和数据可读写。再接通 Linux guest 的 vsock 往返与重连，并在 Android 验证两个 zygote、ADB 及 `sys.boot_completed=1`。最后验收触控和 arm64-v8a、armeabi-v7a 应用，重启后读回应用数据 |

### 内核阶段的执行顺序

1. **收尾混合位宽 ABI。** 已复用固定 Kernarium 的 `aarch32_guest_probe.py` 和 `aarch64_dirty.s`。签名 UMLMinimal 在单 vCPU 上复跑通过 4 KiB ELF 入口追踪、信号帧和寄存器、core dump、并发任务及 A64/A32 原子操作，原脚本返回 0。AArch64 LTP 和 x86 ABI 用例也已复跑。 [混合位宽回归](compatibility-parity.md#无-jit-aarch32)
2. **补齐通用内核回归。** 先核对上游源码、配置和超时，再在 AArch64 Linux guest 验收五项上游已通过用例。`mmap04` 和 `mremap01` 验证映射错误路径和重映射，`clone301` 和 `futex_wait03` 验证进程及等待唤醒，`timerfd01` 验证定时器文件描述符。同时对照 r28 的启动配置和现有 cgroup v2 结果，列出 cgroup v1/混合模式实际所需的控制器和验证方式。所需行为先在 Linux guest 单独验收。 [上游 LTP 清单](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/ltp/verified-tests.tsv) · [cgroup v2 真机结果](compatibility-parity.md#cgroup-与-8-gib-兼容性盘)
3. **分析 SMP 迁移差距。** 已核对每 vCPU 线程、定时器、IPI、信号和地址空间同步的缺口，形成 OHOS 宿主接口与内核补丁的实施顺序。后续从双 vCPU 启动推进到四 vCPU 的 fork/COW、代码刷新和 TSO。 [SMP 迁移分析](smp-port.md)

## Linux 系统启动与会话的既有实施批次

### Ubuntu 无图形系统启动

第一批沿上游通用 `/init`、`boot.env` 和 Linux 共享内核配置走到 `/sbin/init`。以当前 GPT/ext4 和 `hvc0` 路径做独立系统镜像。按锁定的 Ubuntu 软件包版本，核对 systemd、udev、D-Bus 的真实需求。配置起点包含 cgroup v2、`NET`/`UNIX`、inotify 和服务需要的命名空间，并复核当前已启用的 devtmpfs、`FHANDLE`、epoll、signalfd 和 timerfd。外部网卡随联网批次启用。 [上游 Linux 启动契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/Kernarium/README.md#guest-boot) · [systemd 内核要求](https://github.com/systemd/systemd/blob/v255/README)

实施顺序如下。

1. 从 `/init` 追到 `switch_root`、挂载转移和 `/sbin/init`，再核对 rootfs 的 PID 1、`machine-id`、udev、系统 bus 和 `hvc0` 登录。明确所选 systemd 单元使用的命名空间、cgroup 控制器和 ACL，再写内核配置片段及镜像构建入口。
2. 复用现有磁盘 worker，记录新配置加入的内核导入、宿主对象和资源。先通过源码重放、Kbuild、NDK 和 ELF/签名检查。测试包使用独立的磁盘实例，便于从已知种子复跑。 [现有构建入口](maintenance.md#构建-ubuntu-磁盘-shell)
3. 真机从冷启动进入 `multi-user.target`，核对 `/proc/1/comm`、cgroup2 挂载、udev 设备和 D-Bus 请求。启动并回收一个测试服务，用本地 IPC 探针传 FD 和共享内存。第一次由 guest 发起正常关机，观察内核和 worker 退出。第二次启动读回第一轮已同步的数据，再复跑 BusyBox、A64 和 Ubuntu Shell 回归。 [现有真机验收脚本](../app/scripts/check-shell-device.sh)

第一批交付的源码包括配置片段、镜像输入锁定和可复跑的验收入口。若在加载 PID 1 前失败，优先核对启动参数、ramdisk 和挂载转移。若 PID 1 已运行但服务失败，按预先列出的内核配置、宿主导入和用户态单元分别核对。

### 会话管理、基础回归和联网

1. **会话与存储。** 对照上游 `guest_sync` 和 mconsole 的确认语义，设计 OHOS 应用到 worker 的独立控制通道。明确同步、正常关机、重启、启动取消及异常退出的返回和资源所有权。在可丢弃磁盘上验证满盘、I/O 错误和 ext4 journal 恢复，复验正常关机后同盘写回。记录前后台切换和重新附着行为。 [上游同步与管理契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/kernel/common/README.md#suspend-wake-and-the-management-console)
2. **兼容性回归。** 从 Kernarium 已验证的 LTP 清单和 guest 探针选取与本阶段契约对应的用例，先核对相关内核配置和预期 errno。把 OHOS 特有的 HVC 尺寸、worker 退出、存储恢复和资源观测加入现有真机回归。 [上游 LTP 契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/docs/testing.md#ltp)
3. **外部联网。** 顺着 `darwin_net_kern.c`、`darwin_uml_net_*` 和 libslirp provider 核对收发、IRQ FD、定时器、宿主权限及关闭顺序。签名 worker 先验证设备枚举和 DHCP、DNS、TCP/UDP，再跑受控断网恢复。最后用 `apt` 安装一个软件包，执行后关机，重启验证仍可运行。 [上游 libslirp 接口](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/darwin/device/network/slirp/include/uml_slirp_net.h)

系统启动、IPC、同盘读回、ext4 journal 恢复及 guest IPv4 联网已有进程内架构的签名真机记录。专用 ext4 测试盘已验证满盘回写、注入 EIO 和后续写入，HVC 已验证窗口尺寸变更与 `SIGWINCH`。Ubuntu Shell 已验证同一会话切到后台再恢复。HarmonyOS 宿主网络切换和 guest 关机保留各自的验收项。 [系统与联网记录](ohos-shell-port.md) · [进程内回归](compatibility-parity.md#cgroup-与-8-gib-兼容性盘)

## UML 基础兼容性验收

每项在签名、无 JIT 的目标机环境验证。先依据固定 Kernarium 源码和内核配置确定应支持的行为，复用对应的上游测试或常规 Linux 对照结果，再补 OHOS 专项。用例记录启动配置、预期结果、动态导入和真机日志。已有最小启动、持久化及 A64 gadget 回归继续运行。 [上游测试契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/docs/testing.md)

| 子系统 | 基础验收覆盖 |
|---|---|
| 进程、线程与信号 | 动态链接的 Ubuntu 系统程序，`fork`、`clone`、`execve`、`wait`，pthread/futex/TLS，常用信号、定时唤醒、退出码和并发进程回收 |
| 系统服务与资源控制 | systemd/udev/D-Bus 的最小 Ubuntu 用例，按所选配置验证 cgroup 挂载、进程归组、`cpu`、`io`、`memory` 和 `pids` 的实际限额或统计。所需 cgroup v1/混合模式另做用例 |
| 内存与 A64 执行 | 匿名及文件映射、私有写时复制、`mprotect`、共享内存、跨页访问、可恢复 fault、代码失效与进程隔离。用 Ubuntu 的真实工作负载和小型定向用例交叉验证 |
| 混合位宽 | ARM/Thumb ELF32 的 TLS、信号和返回后复跑 A64。在 x86-64 Ubuntu 分别验证 Linux ELF64、i386 ELF32 及长模式 `int 0x80` 的低 32 位参数和完整寄存器保留 |
| 终端与 IPC | pipe、Unix socket、epoll/eventfd，`hvc0` 字节双向、PTY/devpts、作业控制、尺寸变更与 `SIGWINCH`，控制台关闭和 guest 退出的顺序 |
| 存储与文件系统 | 沙箱独占、ext4 读写及同步、满盘和 I/O 错误反馈、正常关机、异常中断后的 journal 恢复和同盘重启。保留已有磁盘 POC 并增加异常路径 |
| 网络与用户态软件 | 启用适配后的 guest 网络，验证地址配置、DNS、TCP/UDP 和宿主断网恢复。用发行版 `apt` 安装并运行一个小包，覆盖动态链接、网络、文件写回和再次冷启动 |
| 启停与资源 | 前后台切换、终端重新附着、取消启动、正常关机、worker 异常退出和后续重启。记录空闲 CPU、内存、首个提示符时间和持续输出时的队列上限 |
| Virtio 和显示输入 | 控制台双向传输、队列唤醒、连接断开及资源回收。2D 验证持续帧与末帧交付、分辨率切换、画面恢复和输入释放。vsock 最小用例用 Linux guest 验证双向传输及重连 |

这张表供定位回归和规划后续对齐使用。当期执行范围和结束条件见[当前实施批次](#当前实施批次与结束条件)。

## Ulix 与 WineTong 的设备和桌面验收

1. **先跑通 Virtio 传输。** 对照上游 `virtio_uml` 前端与 vhost-user 后端，明确内存表、FD 传递、队列通知、挂起和断连。使用非图形设备验证一个请求往返、后端断开后 guest 能返回错误、多次启动后资源能回收。 [上游设备传输](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/docs/architecture.md#devices-and-graphics)
2. **独立验证 OHOS 呈现。** 用 `XComponent`/`NativeWindow` 显示已知帧，验证 worker 到前端的画面交接、buffer/fence、缩放和前后台恢复。这个 POC 可和 Ubuntu 基础批次并行。然后接入 guest DRM/Virtio-GPU 扫描输出和 Virtio 键鼠。依据 Xfce 实际所需能力验证 2D 路径或选择可用的 OHOS 渲染后端。Kernarium 模拟器的 llvmpipe 会生成并执行宿主代码，当前目标机的渲染方案需单独验证。 [OpenHarmony NativeWindow](https://github.com/openharmony/docs/blob/master/en/application-dev/graphics/native-window-guidelines.md) · [上游图形架构](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/docs/graphics.md)
3. **集成 Xfce。** 使用第 1 阶段 Ubuntu 系统镜像的构建链增加桌面会话。核对 udev、设备 ACL、VT 与旧 UML tty 的设备号归属，以及 `hvc0` 的诊断路径。真机完成登录、键鼠、窗口调整、前后台和正常关机。记录首帧耗时、刷新、CPU 和内存，再据负载判断 SMP、3D 或音频是否进入下一批。加入 SMP 时独立验证 IPI、并发页表、代码失效和退出。

Virtio Console 已验证真实 guest 队列往返和失联后的设备注销。Virtio-GPU 2D 已接通 Ubuntu Xfce 和 Wine 虚拟桌面，当前模式为单个 640×480 扫描输出。前后台恢复、动态分辨率和 Wine 10 拖动仍各自需要验收。 [真机记录](compatibility-parity.md#linux-兼容性) · [当前扫描输出配置](../runtime/display/frame_channel.hpp)

## 第 3 阶段与 Android r28 发布包复用

第 3 项以 `lineage24-mainline6.18-4k-20261115-los24-r28.tar.gz` 为输入。发布的 SHA-256 为 `1c33d658dca10a5826d11958315ff9421724145a31d22fae1700a8e4e731f529`。该包的清单标明 Android 17、LineageOS 24 r28 `user`、arm64、4 KiB guest 页。已核对整包、系统盘和七个分区的 SHA-256，以及盘内 `init_boot` 的 kernel-less Android boot v4 ramdisk。真机已进入 second-stage init，产品侧剩余验收包括 `/metadata`、`/data` 和系统服务初始化。 [真机验收](compatibility-parity.md#android-r28-first-stage) · [r28 存储与启动契约](https://github.com/imxieyi/Kernarium/blob/1.0b15-release/android/lineage-24/README.md#static-disk-and-boot-contract)

验证目标是把 `guest/system.img` 原样挂为只读 `ubd0r`，按 `guest/partition-layout.json` 读取盘内的 `init_boot`，沿用 `boot/kernel-command-line.txt` 的设备约定。OHOS 端按同一布局为每个实例创建稀疏 GPT `ubd1`，由 Android 首次启动时格式化 `metadata` 和 `userdata`。r28 包内的 `darwin-uml` 内核带 `TEXTREL` 及 Darwin 导入，需要以 Android 6.18 内核切片和 OHOS overlay 构建目标 ELF。r28 随包内核 `6.18.60-g51ccd1d883a7`、同页独立 `vd2` 内核和 Linux 参考切片对应各自的源码树。Android 批次须记录所选树、ABI 及对系统盘的兼容证据。 [发布页内核描述](https://github.com/imxieyi/Kernarium/blob/93b26e2c51e10bbdc3281841cf634c44306688dd/kernel/mainline-6.18/artifacts/accepted-android-4k.env) · [OHOS ELF loader](../runtime/loader/elf_image.c#L280)

### AArch32 前置验证

保留 AArch32 支持和原样复用 r28 的路线。r28 使用 `zygote64_32`。基础 ABI 的签名回归已通过，完整上游驱动纳入批次 A。Android 集成时验收两个 zygote 和实际应用。 [r28 产品 ABI](https://github.com/imxieyi/Kernarium/blob/1.0b15-release/android/lineage-24/README.md#android-product) · [AArch32 验收](compatibility-parity.md#无-jit-aarch32)

### Android 集成顺序

1. **内核和双盘。** 按所选内核树重放产品配置和 OHOS 补丁。核对 4 KiB guest 页、EROFS/Zstd、ext4、BinderFS、SELinux enforcing 和内核 ELF 绑定，运行 first-stage init。验收只读分区挂载，以及首次格式化并挂载可写数据盘。
2. **系统进程和调试链路。** 结合 A32 POC 验证 `zygote64_32` 的两个 zygote、Binder 和系统服务。利用共用 Virtio 传输接入 ADB/vsock，并核验启动日志和重连。 [r28 ADB 契约](https://github.com/imxieyi/Kernarium/blob/1.0b15-release/android/lineage-24/README.md#debugging-and-adb)
3. **Android 桌面和应用。** 在已验证的 OHOS 呈现路径上，按 r28 的 Virtio-GPU、Virgl/Venus、minigbm 和 DRM composer 契约核验渲染，接入触控。记录 `sys.boot_completed=1`。双 ABI 路线分别安装运行 arm64-v8a 和 armeabi-v7a 测试应用，再验证重启后读取应用数据。 [r28 图形契约](https://github.com/imxieyi/Kernarium/blob/1.0b15-release/android/lineage-24/README.md#graphics)

## 每批完成条件

1. 开工前写清上游实现和调用链、依赖配置、已有共享补丁、OHOS 替换点及所有权。每批聚焦一个可独立验证的行为。对影响路线的未知项，先写明预期和失败后如何调整，再做 POC。
2. 内核主题提交导出补丁，从干净基线核对重放树。用对应的 Kbuild 和 NDK 构建，检查 ELF 导入、宿主绑定、段权限和签名。HAP 装配记录实际消费的内核、worker 和镜像哈希。
3. 在签名真机环境复跑关联的上游用例、OHOS 回归和本批端到端验收。记录具体结果、日志及适用配置。由故障暴露出跨层契约变化时，先更新调用链分析和预期，再安排改动。 [仓库维护规范](maintenance.md) · [上游测试契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/docs/testing.md)
