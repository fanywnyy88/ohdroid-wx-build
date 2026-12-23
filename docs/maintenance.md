# 维护与构建指南

## 借鉴 Kernarium 的方式

沿用 Kernarium 的固定源码、可重放补丁、版本化 ABI 和独立产物发布方式。HarmonyOS 自己维护 Kbuild 的宿主选择、NDK 运行时构建图和 Hvigor 应用工程。Apple 版继续作为源码和行为参考。测试从原项目借用可复用的验收逻辑，按 OHOS 实际的接口和运行条件调整。

| 目录 | 纳入 Git | 构建输出或本地输入 |
|---|---|---|
| `kernel/mainline-6.18/` | Kernarium 版本锁、OHOS 补丁顺序与配置、内核构建入口及被选用的产物描述 | Linux Git 缓存、重放 checkout、Kbuild 输出 |
| `runtime/` | Native worker、运行时模块、构建目标及模块验证 | 对象、共享库、运行时 ABI 检查记录 |
| `graphics/guest/venus/` | Mesa/Venus guest ICD 的版本锁、补丁、着色器、构建入口及 Linux Vulkan 回归 | Mesa 源码归档、重放树、guest sysroot、ICD 和测试二进制 |
| `app/` | ArkTS、桥接代码、资源、包配置、依赖锁和签名脚本 | SDK、证书和 profile、HAP 及生成文件 |

`runtime/` 和 OHOS 内核 overlay 随首个实际实现加入。派生自 Kernarium 或 Linux 的代码在引入时保留其适用的 SPDX、版权及许可证文本。以模块为单位记录来源。对外分发时同步准备对应源码、补丁、构建脚本、第三方许可和声明。

Linux DRM/Virtio-GPU 补丁由 `kernel/` 维护，HarmonyOS 宿主 renderer 由 `runtime/` 维护。Linux guest 的 Vulkan ICD 独立重放和构建，应用装配消费选定的 guest 架构与发行版产物。原版 DXVK 2.6.2、Wine 会话配置及 D3D 产品验收由 WineTong 维护。 [共享 Venus 构建与回归](../graphics/guest/venus/README.md)

## 内核开发工作流

1. `kernel/mainline-6.18/kernarium.rev` 锁定 Kernarium。固定版本的 `kernel/mainline-6.18/patches/metadata.env` 定义 Linux stable 来源、完整提交、源码树及两段补丁序列。校验重放结果后，将其作为 OHOS 主题分支的基线。
2. 内核源码改动进入主题分支。按行为拆分主题，如 OHOS 构建接线、信号帧、时钟和内存。需要改动上游共用逻辑时，单独成主题并写清影响。项目 Git 记录导出的 OHOS 补丁、顺序、配置及期望最终树。
3. 从固定基线重放 OHOS overlay，检查可应用性和树哈希，再进入独立的 Kbuild 输出目录。基线升级时审阅上游变化、重放 OHOS 主题、更新树与配置，并重建及复验依赖它的产物。单纯重放产生的 commit ID 和真实二进制哈希按实记录。

### 如何把上游补丁变成 OHOS 工作项

按启动依赖逐个审阅相关上游补丁，理解它改变了哪项 guest 或宿主行为。实施按可独立验收的主题组织，贴近原补丁只在边界一致时有意义。一项 OHOS 行为可以涉及多个上游补丁，也可以横跨内核和 worker。

| 启动主题 | 优先读的上游修改 | OHOS 增量 |
|---|---|---|
| Kbuild 与目标 ABI | arm64 UML 架构、宿主构建接线、固定参数的 bridge | 建立 OHOS 编译入口，分别验证内核对象、宿主对象和桥接布局 |
| 信号与线程 | Darwin 宿主服务、故障归属、载体 CPU 编号 | 适配信号帧与载体线程 |
| 物理内存和窗口 | 原生地址布局、物理内存提交、用户访问和映射同步 | 复用 guest 内存语义，替换 native backing、映射和回收实现 |
| 时钟、控制台和停止 | SMP/IRQ 基础、idle 等待、控制台输出和 run end | 单 vCPU 的定时、唤醒、控制台和可控退出 |

审阅记录写清上游主题、复用的契约、OHOS 修改和通过标准。共享的 arm64 UML、软件 MMU 和 guest 修复随基线重放。仅服务 Apple 的构建与运行路径由 OHOS 目标的选择规则隔离。跨内核与 worker 的变更在同一次评审中说明 ABI 是否变化，并核对两侧的验证结果。

每批开工前，从实际构建目标追到原实现、调用者和资源生命周期，列出平台差异、复用方案、前置条件和可独立运行的验收用例。会影响路线的未知项先做单项探针，预先写明预期观察和结果各自对应的决策。进度按已通过的批次汇报，并单列仍依赖探针的工作和顺序。发现跨批次的契约变化时，先补齐调用链审查并更新影响范围和验收，再实施修改。

### 准备当前内核基线

准备脚本在 Linux 构建机上运行，依赖 Git、Python 3、tar 和用于串行化同一工作副本的 `flock`。切换 Kernarium checkout 到 `kernarium.rev` 指定的提交后，脚本从该提交提取重放工具和内核输入，在临时副本上应用本仓库的构建机兼容补丁。上游工具的原子目录发布从 Darwin `renamex_np` 换成 Linux `renameat2`，源码和缓存写入 `.build/kernel/mainline-6.18/<Kernarium commit>/`。本地 Git 提交者身份需能用于 `git am`。

```sh
git clone https://github.com/imxieyi/Kernarium .build/upstream/kernarium
git -C .build/upstream/kernarium checkout --detach "$(cat kernel/mainline-6.18/kernarium.rev)"
bash kernel/mainline-6.18/prepare-source.sh .build/upstream/kernarium
bash kernel/mainline-6.18/prepare-source.sh .build/upstream/kernarium --verify
```

已有 Linux Git 缓存时，准备命令追加 `--no-fetch` 即可离线重放。`--verify` 独立验证已有分支、源码树和桥接头，使用同一参考 checkout。

`prepare-x86-source.sh` 从锁定的 AArch64 参考树重放 Kernarium 的 x86 用户态切片，再应用共享 OHOS overlay、x86 替换补丁和切片补丁。共享 overlay 变更后，两条切片都要重放并核对最终树。x86 的重放结果写入 `x86_64/series.tsv`，该哈希同时供源码准备和 `winetong` 的 Kbuild 检查。 [x86 源码准备入口](../kernel/mainline-6.18/prepare-x86-source.sh)

## 三段构建

1. **内核。** Kbuild 在独立输出目录中运行。构建机工具使用构建机编译器，内核对象按 freestanding 规则生成 ELF，UML 中会调用宿主 libc 的对象用 OHOS SDK。生成的 ELF 与内核配置、源码树、桥接 ABI、工具链版本一起记录。
2. **运行时。** 用 OHOS NDK 的 CMake toolchain 构建 arm64-v8a。纯逻辑单元测试可用构建机编译，宿主调用和 ABI 需要目标环境验证。依赖通过版本和受控前缀选定。`uml-launcher` 线程在 App 进程内调用 Native worker，和 ArkTS 界面通过版本化消息及会话 FD 通信。
3. **应用包。** 继续用 `app/` 的 Hvigor 与签名脚本。装配之前明确给出选定的内核和运行时产物，核查 ABI 及 ELF 装载段。打包完成后记录 HAP 和包内 ELF 的哈希，关联配置、签名类型、设备和验证结果。HAP 打包单独执行，Kbuild 下载和构建在独立步骤完成。 [应用构建与签名](../app/README.md)

OHOS 自建的 C/C++ 代码在 Debug 和其他构建配置中均至少使用 `-O2`。Debug 保留构建原有的调试信息和断言设置。三个 HAP 和独立 UML worker 共用这一规则。内核用 `CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE` 选择 Kbuild 的 `-O2`。 [OHOS 原生编译配置](../runtime/ohos-native-optimization.cmake)

### 内核配置合成

`build-disk-kernel.sh` 是磁盘类内核的统一配置入口。每个 profile 以 `ohos-shell.config` 和 `ohos-disk.config` 为基础，按下表追加所需片段。AArch64 系统 profile 另统一追加 `ohos-aarch32.config`。脚本把输入合并为 `disk.config`，Kconfig 解析依赖后生成参与编译的完整 `.config`。验收和 LTP 使用这一份最终配置。

| Profile | 基础片段以外的配置 |
|---|---|
| `disk` | 基础磁盘探针 |
| `ubuntu-system` | Ubuntu 系统服务与 ARM 兼容 ABI |
| `ubuntu-network` | Ubuntu 系统、网络与 ARM 兼容 ABI |
| `ubuntu-network-smp` | Ubuntu 联网配置加 SMP、v1 cpuset 和跨进程内存的诊断片段 |
| `ubuntu-network-smp-io` | 在 SMP 诊断配置上启用事件追踪、fs-verity、内存规整和 Virtio-vsock |
| `ubuntu-network-smp-reclaim` | 在 I/O 诊断配置上启用 free-page reporting，配对 2 GiB 原版对齐测试 |
| `ubuntu-linux-parity` | 在回收诊断配置上叠加 Linux 文件系统和网络选项，配对 Kernarium 配置探针 |
| `ubuntu-linux-hardening` | 在 Linux 对齐配置上启用强栈保护、hardened usercopy、64 KiB VMAP 栈和 checkpoint/restore |
| `virtio-poc` / `gpu-2d` | Ubuntu 系统与 Virtio，`gpu-2d` 加图形片段 |
| `ulix/kernel/desktop.tsv` | Linux 系统服务、网络、Virtio、2D、Virtio 输入和 Ulix UI 所需内核选项，加共享产品 CPU 上限片段 |
| `ulix/kernel/linux-parity.tsv` | Ulix 的 ARM64 候选配置，加 SMP、内存回收、Linux 文件系统、网络和 Virtio-vsock 以及内核加固选项。配对单 vCPU worker，禁用诊断事件追踪 |
| `winetong/kernel/desktop.tsv` | Ubuntu 系统、网络（内核 DHCP）、Virtio、2D、终端配置、SMP 与共享产品 CPU 上限片段（`CONFIG_NR_CPUS=16`）、Virtio-vsock 和 loopback，加 x86-64/i386 用户态切片；会话核数由启动参数 `ncpus=` 选择 |
| `winetong/kernel/smp.tsv` | WineTong 桌面配置加 SMP（诊断配置保留 64 个 CPU 槽位）、CPU 热插拔、跨进程内存和 `AF_PACKET` 的诊断片段 |
| `winetong/kernel/linux-hardening.tsv` | 与 `ubuntu-linux-hardening` 共用已对齐的 Linux 片段，配对 x86-64/i386 诊断 worker |
| `app/guest/android/first-stage.tsv` | Ubuntu 系统共用能力、网络、Virtio、Android 启动能力与 ARM 兼容 ABI |
| `hongyun/kernel/first-stage.tsv` | OpenHarmony 7.0 客体的 ARM64 UML 配置，锁定 Binder、AccessToken 和客体兼容补丁重放结果。配对 2D gadget worker。 [鸿运构建说明](../hongyun/README.md) |

共享设备能力由独立片段提供：`ohos-virtio-input.config` 提供 Virtio 输入，`ohos-virtio-vsock.config` 提供 vsock 传输，`ohos-sock-loopback.config` 提供 loopback 传输。发布产品通过 `ohos-smp-product.config` 把 `CONFIG_NR_CPUS` 收到 16，与共享运行时的 `UML_OHOS_MAX_CPUS` 对齐；诊断 profile 继续使用 `ohos-smp.config` 的 64 个槽位。

产品清单按顺序列出 `slice`、`feature` 和 `fragment`。片段前缀 `@kernel/` 指向共享目录，其余路径相对产品清单。带产品补丁的清单使用 `source-tree` 锁定共享与产品补丁全部重放后的源码树，并在产品目录记录重放命令。构建产出 `vmlinux.contract`，记录 guest 切片、内核源码树、配置哈希和宿主导入身份。worker 用 `-DUML_OHOS_KERNEL_CONTRACT=/path/to/vmlinux.contract` 读取和校验这些输入，再用 CMake 选项启用所需的显示、输入和 vsock 后端。

共享行为的选项放在共享片段。架构、设备或诊断选项放在会消费它的片段。`CONFIG_COMPAT_32BIT_TIME` 分别由 AArch32 和 x86 兼容切片要求，两份片段不会在同一构建中合成。追溯设备结果时以产物的 `.config` 与哈希为准。 [配置入口](../kernel/mainline-6.18/build-disk-kernel.sh)

ARM64 和 x86-64 guest 可以通过 `feature<TAB>hostfs` 选择同一份 HostFS 补丁、配置和宿主导入清单。worker 只转交调用方授权的目录 FD。guest 按槽位挂载，并用 `uid=`、`gid=` 指定 guest 可见的所有者。省略这两个选项时使用 guest root。挂载内的所有者设置不会修改宿主文件的 UID/GID。 [共享 HostFS 补丁](../kernel/mainline-6.18/ohos-patches/hostfs-share-OHOS-directory-slots-with-guest-ownership.patch)

目前优先交付可复核的内核源码重放和独立的无 JIT native 构建。首个产物构建成功后，按实际产物字段增加最小清单，由打包入口校验。

当前 OHOS NDK 自带 Clang 15.0.4，编译上游 Linux 6.18 构建脚本的 `__counted_by__` 探针时会拒绝该属性。此版本已用于最小配置的对象验证，完整内核构建时要继续核对编译器与 OHOS NDK sysroot 的兼容性。构建机使用 `dnf` 安装 Kconfig 所需的 `bison`、`flex` 和随之使用的 `m4`，以及 initramfs 工具 `cpio`。完整参考内核的 BTF 构建还需要上游要求的 `pahole` 和 libelf。 [OHOS 对象检查](../kernel/mainline-6.18/README.md)

### 构建 OHOS 软件 MMU

运行时准备脚本从内核使用的同一 Kernarium 提交导出 ABI 头、内存模块和许可证，对独立副本应用 POSIX 补丁。输出目录需为新目录。Kernarium 的软件页表、generation 和代码版本逻辑由 CMake 编译，OHOS 的原生窗口和共享文件接口保存在 `runtime/memory/`。

```sh
bash runtime/kernarium/prepare-source.sh .build/upstream/kernarium .build/kernarium-runtime
cmake -S runtime -B .build/runtime-mmu-host \
  -DUML_KERNARIUM_SOURCE="$PWD/.build/kernarium-runtime" -DUML_BUILD_MMU_CHECK=ON
cmake --build .build/runtime-mmu-host
ctest --test-dir .build/runtime-mmu-host --output-on-failure

ndk=/path/to/openharmony/native
cmake -S runtime -B .build/runtime-mmu-ohos \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$PWD/.build/kernarium-runtime" -DUML_BUILD_MMU_CHECK=ON
cmake --build .build/runtime-mmu-ohos
```

用 `check-shell-imports.sh` 的第三个参数 `libuml_ohos_mmu.a` 核对内核的 MMU 导入。签名测试 HAP 可把 `libuml_mmu_check.so` 放入测试模块的 `libs/arm64-v8a`，通过 `StartWorker` 调用 `libuml_mmu_check.so:UmlMmuCheckMain` 并传入应用的 cache 目录。测试报告为 `mmu_check passed=1`。

### 构建 OHOS A64 gadget 代码区

从 `kernel/mainline-6.18/kernarium.rev` 锁定的 Kernarium 快照重放 `runtime/kernarium/elf-gadget-bank.patch`，适配其中的 `darwin/cpu/arm64/` 及 `darwin/platform/host_capabilities.hpp`。ELF 检查复用该快照的 `tests/tooling/support/a64_pc_relative.py`，按 `tests/tooling/arm64/test_gadget_region_layout.py` 核对实际指令和布局。准备脚本导出所需许可证。

```sh
bash runtime/kernarium/prepare-source.sh .build/upstream/kernarium .build/kernarium-a64
ndk=/path/to/openharmony/native
cmake -S runtime -B .build/runtime-a64-ohos \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$PWD/.build/kernarium-a64" -DUML_BUILD_A64_BANK_CHECK=ON \
  -DCMAKE_BUILD_TYPE=Release
cmake --build .build/runtime-a64-ohos --target uml_a64_bank_check
python3 -B runtime/kernarium/check-a64-bank.py .build/kernarium-a64 \
  "$ndk/llvm/bin/llvm-readobj" .build/runtime-a64-ohos/libuml_a64_bank_check.so
```

制作签名测试 HAP 时，将 `libuml_a64_bank_check.so` 放入 `libs/arm64-v8a`，在平台 PoC 中以 `StartWorker` 调用 `libuml_a64_bank_check.so:UmlA64BankCheckMain`。安装后使用 `umlPoc` 启动参数，检查 `UMLPoC` 标签下的 `a64_bank_check passed=1 event=1 count=2`。此用例验证签名代码区、C++ helper 与汇编入口、寄存器布局和事件返回。 [应用构建与签名](../app/README.md)

### 构建并验收 A64 执行器

`runtime/kernarium/a64-executor.patch` 使用同一固定提交的 `darwin/cpu/arm64/gadgets/` 和 `darwin/cpu/gadget_body_arena.hpp`。目标链接上游解码器、执行循环、代码缓存与软件 MMU。当前 NDK 的 libc++ 提供 experimental PMR 基础接口，由快照中的 `darwin/cpu/gadget_pmr.hpp` 补齐执行器所需的临时单调分配。配置探针按实际的 NDK 标准 PMR 编译和链接结果选择实现。

在重放了执行器补丁的源码快照和上面的 OHOS 构建目录中启用验收目标。

```sh
cmake -S runtime -B .build/runtime-a64-ohos -DUML_BUILD_A64_EXECUTOR_CHECK=ON
cmake --build .build/runtime-a64-ohos --target uml_a64_executor_check
python3 -B runtime/kernarium/check-a64-bank.py .build/kernarium-a64 \
  "$ndk/llvm/bin/llvm-readobj" .build/runtime-a64-ohos/libuml_a64_executor_check.so
```

将 `libuml_a64_executor_check.so` 装入调试签名 HAP 的 `libs/arm64-v8a`，通过 `StartWorker` 调用 `libuml_a64_executor_check.so:UmlA64ExecutorCheckMain`，传入应用的 cache 目录。在 `UMLPoC` 标签下确认 `a64_executor_check passed=1`。 [应用构建与签名](../app/README.md)

### 构建和装配 UML Minimal Alpine 终端

UML Minimal 只保留 Alpine 终端验证。应用从 `uml-alpine.img.gz` 磁盘直启，内核参数为 `root=/dev/ubda1 rootfstype=ext4 init=/usr/local/sbin/uml-init`；guest 在 `hvc0` 上启动 BusyBox shell。initramfs、Ubuntu/GPU、Android first-stage、host GPU/Vulkan、平台 POC 和磁盘/显示探针均已移除。

Ulix、WineTong 和 Ohdroid 通过 `runtime/worker/build-worker.sh` 构建公共 worker。入口从 `vmlinux.contract` 读取内核能力，产品包装只声明执行引擎、设备能力、renderer 和外部依赖前缀。各自的 HAP 用类型化启动描述传入设备、介质、内存和 guest 参数。开发载体 `app` 通过 `app/worker` 添加自己的诊断入口。四个装配入口通过 `runtime/worker/stage-execution.sh` 统一校验 worker 执行后端、按需加入 `ALLOW_WRITABLE_CODE_MEMORY` 并写入执行记录。装配在复制产物前比较内核实际导入清单与 worker 的提供方指纹。类型化 launcher 在打开 worker 时比较两边各自生成的启动身份。

公共入口为 `UmlWorkerRun`，启动结构和显示、输入协议纳入同一份配对指纹。开发载体的 shell 诊断也使用进程内结构体。产品装配校验 `vmlinux.contract` 中的 guest 架构、内核桥接 ABI 版本及指纹、导入摘要。桥接 ABI 版本从内核重放树和 runtime 各自生成的身份头读取，以识别导入符号和指纹相同的 ABI 28 与 29。装配要求指定 renderer 时，同时校验 worker 内的 `2d`、`virgl` 或 `venus` 标记。worker 构建前先按 `renderer-contract.txt` 核对 virgl prefix 与当前 `kernarium-virglrenderer.tsv` 和本地补丁一致，清单或补丁变更后未重建的 prefix 被拒绝，并把摘要写进 `worker-contract.txt`。共享前端导出的参数个数以 `runtime/frontend/native_frontend.cpp` 为准，`runtime/frontend/stage-sources.sh` 装配各产品时用 `check-declarations.py` 核对产品 `Index.d.ts` 的声明；参数个数不符的调用在设备上被 `EINVAL` 拒绝，桌面收不到画面。 [产品配对脚本](../kernel/mainline-6.18/check-shell-pair.sh) · [渲染器前缀检查](../runtime/display/virgl-deps/check-prefix.sh) · [前端声明检查](../runtime/frontend/check-declarations.py)

```sh
cmake -S app/worker -B .build/alpine-worker \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$PWD/.build/kernarium-a64" \
  -DUML_OHOS_KERNEL_CONTRACT="$PWD/.build/kernel/vmlinux.contract" \
  -DUML_OHOS_SLIRP_PREFIX="$PWD/.build/slirp-prefix" -DCMAKE_BUILD_TYPE=Release
cmake --build .build/alpine-worker --target uml_shell_worker
bash app/scripts/build-alpine-disk.sh .build/alpine-disk \
  .build/alpine/alpine-minirootfs-3.24.4-aarch64.tar.gz
bash app/scripts/stage-shell.sh .build/alpine-stage \
  .build/kernel/vmlinux .build/alpine-worker/libuml_shell_worker.so \
  .build/alpine-disk/uml-alpine.img.gz
```

启动 `EntryAbility` 时传 `--ps umlShell alpine`。guest 的 `/usr/local/sbin/uml-init` 在 `UMLConsole` 打印 `ULIX_GUEST_READY`，用 `--ps umlInput 'uname -m'` 期望 `aarch64`，`--ps umlInput 'exit 0'` 后 guest poweroff，`UMLShell` 的 `worker_result` 为 `errno=0`。安装签名包后可用 `bash app/scripts/check-shell-device.sh <hdc设备标识> <新的日志目录>` 复跑。 [应用构建与签名](../app/README.md)

Kbuild 输出可另外运行 `python3 -B kernel/mainline-6.18/check-ohos-host-bindings.py <Kbuild输出目录> <OHOS NDK libc.so>`。此检查对照宿主对象的未定义符号、libc 导出和最终 vmlinux 定义，定位在静态链接阶段绑定到同名内核实现的调用。

### Ubuntu 磁盘 shell（已退役）

UML Minimal 不再提供 Ubuntu/GPU、Android first-stage、initramfs、平台 POC 或磁盘/显示探针流程。原 Ubuntu 磁盘、`uml-shell-initramfs` 和 `tools/rootfs` 的 app 诊断命令仅保留为历史记录，不再适用于当前应用。产品级 Debian 桌面见 Ulix 构建段。

### 构建 Ulix 桌面 HAP

Ulix 使用同一份 Ulix 桌面内核和 OHOS worker 承载一个 Debian 13 arm64 Xfce 桌面。内核启用 UBD、HVC、NAT、Virtio-GPU、Virtio 输入和 Linux 虚拟终端。HAP 打包预装 Xfce 的 Debian 磁盘种子，桌面由 guest 内的 `ulix-desktop.service` 启动。 [Ulix 构建与离线验收](../ulix/README.md)

以 `ulix/kernel/linux-parity.tsv` 构建 Linux 能力对齐候选包时，桌面使用新内核，应用代码与磁盘种子不变。构建与配对参数见 [Ulix 构建与离线验收](../ulix/README.md)。
