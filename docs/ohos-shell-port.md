# arm64 UML shell 的 OHOS 宿主迁移

> 当前 UML Minimal 只保留 Alpine 磁盘直启终端（`app/README.md`）。本文记录的 initramfs、Ubuntu/GPU 和 Android first-stage 流程已退役，作为宿主迁移历史保留。

目标是在真机上冷启动真实 UML，经签名 gadget 引擎进入 arm64 Linux shell，执行外部命令并由 guest 正常关机。以 `kernel/mainline-6.18/kernarium.rev` 固定的 Kernarium 为参照。内核侧路径来自按该版本重放的 Linux 源码，运行时路径来自同一版本的 Kernarium。

## 启动链与迁移边界

1. **运行会话与宿主窗口。** `darwin/emulator/src/emulator.cpp` 先准备参数和运行上下文，计算并保留 native window，再调用 ELF 入口。OHOS 的 `uml-launcher` 原生线程在 App 进程内持有窗口、ELF、RAM backing 和控制台 FD。ArkUI 保有自己的主线程。签名代码页直接从安装后的只读文件映射为 RX。数据页完成重定位后按段设置权限。窗口容量要与 `arch/um/kernel/um_arch.c` 的实际 ELF 基址、guest RAM 大小、辅助区及 stub 上限一致。
2. **入口、载体与 IRQ。** `arch/um/os-Darwin/main.c` 调用 `linux_main`，退出前等待内嵌线程退场并停止 IRQ 与定时器。`os-Darwin/skas/process.c` 在启动线程上等待关机，Linux task 在固定载体线程上切换。OHOS 维持相同的栈切换与销毁顺序，按 NDK 的 ucontext 和 pthread ABI 实现宿主钩子。物理信号掩码、UML 的逻辑 IRQ 状态和同步 fault 恢复分别维护。
3. **页表与 AArch64 用户态。** `arch/um/kernel/skas/mmu_darwin.c` 向 `darwin/memory/mmu/static_api.cpp` 发布 guest 地址空间、generation 和失效操作。`userspace` 在进入 guest 前激活 generation，`darwin/runtime/guest_selector.cpp` 把寄存器、FP 状态和 TLS 传给当前引擎，内核再处理 syscall、fault 或退出事件。OHOS 保留这条闭环，使用沙箱文件支持物理 RAM 的共享别名，并保留软件 MMU 请求的 guest 权限与代码失效语义。
4. **无 JIT 执行。** `darwin/cpu/arm64/gadgets/engine.S` 的 Mach-O 节、前缀和 gadget 排序需要迁到 ELF，保留 AAPCS64 调用、寄存器保存和分支范围。解码与指令语义继续复用固定版本。guest 的 HWCAP、TLS、异常行为和可运行的 A64 指令集由所选引擎一致定义。执行器只跳到包内签名 gadget，解码记录和 guest 指令页使用数据权限。
5. **控制台及关机。** 启动线程拥有一份参数和命名 FD 的副本。UML 通过会话 FD 收发控制台数据，initramfs 通过 `initrd=` 传入。同一会话记录 `darwin_uml_guest_shutdown` 和内核入口返回值。运行库按故障所属的线程分派信号并恢复宿主处理器。会话退出时等待载体退场，清除信号目标，释放映射和 FD，并记录 App PID 与启动线程 TID。

2026-11-20 用源码 `e251069` 的调试签名包在 HarmonyOS 2in1 真机上复验进程内启动。Ulix 在 App PID `35362` 下的 `uml-launcher` 线程 `36023` 启动 Ubuntu arm64，到达 `root@ulix`。WineTong 在 App PID `36960` 下的 `uml-launcher` 线程 `37390` 启动 Ubuntu amd64 和 Wine 桌面，输出 `WINETONG_PE32PLUS_PE32_IO_OK`。UMLMinimal 的两轮 `verify` 均在 PID `39607` 下启动并结束各自的线程，解析全部 117 个内核导入并完成 AArch64 ABI 检查。arm64 与 x86 内核的补丁序列都在独立基线上重放并校验了最终源码树。

## 适配批次和测试入口

| 批次 | 实现范围 | 验收 |
|---|---|---|
| 宿主入口与文件 | 入口、控制台、启动参数、宿主信息、FD 及 errno 转换。对照 Darwin 的 `main.c`、`util.c`、`file.c`、`compat.c` 与 Linux 同名 wrapper。复用 NDK 对应的 POSIX 接口，保留 Darwin 兼容层里和 UML 打印、退出及资源归属相关的行为 | NDK 编译与链接。覆盖短读写、EINTR、EOF、标准输出重定向、终端关闭，以及失败后的 FD 回收 |
| 单 vCPU 载体、IRQ 和时钟 | 适配 `skas/process.c` 的载体、栈切换和关机握手。按 `smp.c` 对照 CPU0 的 idle 和自旋检查点。用 epoll、eventfd、timerfd 替换 `irq.c` 的 kqueue，并保留注册、屏蔽、唤醒和重复通知语义 | 宿主验证载体启动与 join、另一个线程结束等待、重装定时器、同时到来的 FD 和 timer 事件，以及信号 handler 和 altstack 的恢复 |
| 地址空间与 gadget | 接好 native window 和沙箱共享 backing。移植软件 MMU generation、TLB 和代码失效，再接 ELF gadget 与 `userspace` 的调用和返回。进程切换使用真实 generation，guest 特性和引擎实现一致 | 验证 RAM 别名、映射范围和权限。独立运行 A64 算术、分支、跨页访问、读写保护、同步 fault、TLS 和 syscall 返回。检查 worker 和 gadget ELF 的架构、依赖和页权限 |
| 真机启停与 shell | 按受控启动参数连接真实 kernel、gadget、控制台和 initramfs。完整导入有实现、包内 ELF 身份可复核后，启动内核 | 从新 worker 冷启动，捕获内核 banner、时钟推进和 `UML_SHELL_READY`。执行 `/bin/busybox uname -m` 得到 `aarch64`，执行 `exit 0` 得到 `UML_SHELL_EXIT=0`。核对 guest poweroff 原因、内核入口正常返回、子进程退出。再冷启动一次复核 |

## 导入审查

启用 `ohos-shell.config` 的 AArch64 ELF 有 105 个强未定义符号，均被动态重定位引用。其中 73 个由 OHOS NDK libc 提供，21 个由 OHOS 内存桥和软件 MMU 提供，其余 11 个属于运行会话和 CPU 执行器。[导入清单](../kernel/mainline-6.18/ohos-shell-imports.tsv)逐项记录符号、是否被重定位引用、OHOS 归属和参考实现，并作为 worker 解析表的输入。运行时的停止 FD 从进入内核起一直有效到载体 join，停止请求先更新状态，再写 FD 唤醒载体。

每批先对照整组原实现及其调用者，再修改和运行该批的验收用例。构建时用 [导入检查脚本](../kernel/mainline-6.18/check-shell-imports.sh) 检查偏差，并校验计划直接绑定的符号存在于选定的 NDK libc。接入真实启动前，对本批增加的导入重复检查，用显式解析器校验所有实际重定位所需的符号。启动测试以闭合的宿主契约为前提。

最小配置关闭网络，且 OHOS 仅在启用 `NETDEVICES` 时链接嵌入式网卡。单 vCPU 在独立 pthread 上进入首个任务栈，内核任务共享该载体，关机后回到 pthread 栈退出。Linux 校准延迟循环期间由定向 POSIX timer 投递时钟，之后把绝对截止时间迁到 timerfd，和 epoll 及停止 FD 一起在载体上处理。同步 fault 由 OHOS AArch64 ucontext 转入 UML 的 fault 路径。arm64 shell 仅使用 A64 指令，当前配置中仍保留的 compat 符号纳入审查，是否对 guest 宣告相应能力由 gadget 实现决定。

OHOS 的内核窗口要求 4 KiB 宿主页。线性 RAM、vmalloc 别名和软件 MMU 的数据指针通过 `MAP_SHARED` 使用相同 backing，guest 执行权限保留在软件页表中。原生窗口的 ELF 页由签名装载器安装，RAM 映射和解除映射均避开该范围。guest 地址空间继续采用 Kernarium 的 generation、批次失效和代码版本契约。内核把 syscall、fault 和其他事件交给共用的 SKAS 循环处理，实际进入 A64 指令流通过 `darwin_uml_enter_guest`。 [构建与验证](maintenance.md#构建-ohos-软件-mmu)

## gadget 到冷启动的实施顺序

从固定 Kernarium 版本的 `darwin/cpu/CMakeLists.txt` 追到 `uml_arm64_gadgets`、`uml_arm64_gadget_executor` 和 `uml_arm64_gadget_engine`。CPU 执行器通过已移植的 `StaticGuestMemory` 读取指令并处理数据访问，运行时适配层通过 `guest_selector.cpp` 和 `static_guest.cpp` 解包与回写内核 ABI。参照 App Store 构建选择已禁用 Mach 线程采样的实现，并从 OHOS 目标图排除 JIT、x86-64 后端和 Apple 应用层。首版面向 AArch64 用户态，关闭 AArch32、SVE 和 SME 的 guest 能力宣告，保留现有内核 ABI 布局。

| 顺序 | 实现边界 | 进入下一步的证据 |
|---|---|---|
| 1. A64 ELF 与构建 | 用 ELF 符号和段属性表达 `engine.S`、`engine/*.inc` 和生成表里的 Mach-O 约定。沿用 bank、forward、vector forward、cold、AFP、veneer、runs 的相对顺序、对齐和相位。把代码指针表放入 RELRO。一起处理 `native_environment.S` 的汇编入口。针对 NDK 隔离 SME 专属汇编、生成表和调用者 | 固定上游源码和补丁可重放。完整 A64 gadget 和所用 C++ 辅助代码链接为 arm64 OHOS ELF。改编上游 `test_gadget_region_layout.py` 的布局判据核对符号、相位、跨段分支、helper veneer 和指针表。检查 `PT_LOAD` 权限、重定位目的地址和动态依赖 |
| 2. 执行器与 CPU 能力 | 复用 A64 解码、流构建、执行器、TLB、代码版本和执行辅助函数。以同一宿主能力描述驱动选择器和 `id_registers.hpp` 的 guest 可见能力。PMR 适配限制在执行器内部，保留构建临时区的重置、对齐和溢出回收，以及共享 stream 独立的生命周期 | 用真实软件 MMU 映射短 A64 程序，覆盖算术和控制流、FP 环境保存恢复、跨页和权限 fault 后恢复、generation 切换与代码失效。覆盖独占对跨执行预算边界和冷 TLB 时的前进性。核对产物不含 JIT 后端，真机确认签名 gadget 代码所在页为 RX、guest 指令及解码记录所在页为数据权限 |
| 3. 内核调用 ABI 与 worker 会话 | 对照 `static_guest.cpp` 完成寄存器、PC、TLS、FP 尾部与 fault 字段的双向传递，验证 `SVC`、`rt_sigreturn`、同步异常、预算耗尽和停止事件。按 `runtime/bridge.cpp` 接入停止 FD、停止状态和去重的关机报告。worker 关联 ELF、native window、RAM、initramfs、console 和载体生命周期 | 独立于内核启动验证参数及寄存器往返、各类事件与资源回收。实际 ELF 的每个重定位都能绑定到 ABI 正确的实现，HAP 内的核心产物身份和签名可复核。正常退出先 join 载体，再释放其仍引用的 fd 和映射 |
| 4. 真实冷启动 | 在前面三步通过后，用目标签名 HAP、真实 UML 和固定的 initramfs 启动 | 两轮冷启动均到达 `UML_SHELL_READY`，外部命令 `/bin/busybox uname -m` 输出 `aarch64`，`exit 0` 后记录 guest poweroff、内核入口返回与子进程退出 |

### 已识别的前置验证

- **LSE。** `engine/exclusive.inc` 的普通 guest 独占写慢路径和重新进入路径会用宿主 CAS/CASP，是否向 guest 宣告 LSE 与这项依赖分别检查。先在 Native worker 通过 `getauxval(AT_HWCAP)` 确认 `HWCAP_ATOMICS`，在该位存在时执行对齐的 CASP。成功时首批可复用上游独占完成路径。若宿主缺少该能力，需先单列保持独占进度和对齐语义的替代实现，重新评估范围。
- **ELF 布局。** 用两个有相位的 RX 区段、跨区段分支、C helper 和一个重定位到 RX 代码的 RELRO 指针做单项探针。探针执行结果预期为 `42`。完整引擎还需按实际分支距离和重定位表验收。
- **汇编工具链。** 本地 OHOS NDK Clang 15.0.4 的 `.arch` 能汇编 CAS，但未开启半精度 `fabs` 所需能力。将同组扩展传给 `engine.S` 的编译器 `-march` 后可汇编完整 A64 代码区。`sme.inc` 使用的 `.arch_extension sme2`、`sme-f64f64` 和 `sme-i16i64` 均被拒绝，首批通过 A64 构建选项隔离 SME 与 AArch32 区段和生成表。
- **C++ 临时存储。** OHOS NDK 缺少 `<memory_resource>`。`libc++experimental.a` 可提供 `<experimental/memory_resource>` 中的基础分配接口，头文件缺少执行器使用的 `monotonic_buffer_resource` 定义。适配时先以 `executor.cpp`、`program.hpp` 和 `gadget_body_arena.hpp` 的调用为边界，用最小接口验证临时缓冲区重用、溢出分配、对齐和 `release()`。

ELF 和 LSE 探针的源码及构建入口在 [`tools/gadget-probe`](../tools/gadget-probe/)。可用 `bash tools/gadget-probe/build.sh "$ndk" .build/gadget-preflight` 构建并输出 ELF 检查信息。用调试签名 HAP 将 `libuml_gadget_preflight.so` 装入 `libs/arm64-v8a`，让平台 PoC 通过 `StartWorker` 调用 `libuml_gadget_preflight.so:UmlGadgetPreflightMain`，在 `UMLPoC` 标签下读取 `gadget_preflight`。 [应用构建与签名](../app/README.md)

2026-11-19，平板上的签名 Native worker 记录 `gadget_preflight result=42 hwcap=ffffffff hwcap2=1000803af3ff lse=1 casp_ok=1`。HAP 的 native 代码签名核验通过。包内 ELF 的探针代码区域以 16 KiB 对齐，位于 RX 装载段。重定位到该区域的指针存于 RELRO，`TEXTREL` 与可写可执行装载段的检查均通过。该结果支持在首台目标设备复用上游 CAS/CASP 路径，并采用 ELF 有序节与 RELRO 指针表。其他扩展仍按实际指令选择需要单独验证。

验证 HAP SHA-256 `a67311b1467f973ad00b168dabbe422522bb1af6dd7688d7c42a2122958b76e3`。包内探针 ELF SHA-256 `89f3e93ac50e854bd8ad73739344972e94c7ce61a10e5ec713b56bfe9aeb67e9`。

### A64 ELF 验收

干净快照两次构建的 OHOS ELF 逐字节一致。A64 代码区共 2,420,056 字节，7 个区段的顺序、相位和分支目标通过逐指令检查。指针表的 21,762 条相对重定位均位于 RELRO，动态依赖为 `libc.so`、`libc++_shared.so` 和 `libhilog_ndk.z.so`。HAP 中的代码区、指针表及重定位内容与构建产物一致。

2026-11-19，平板上签名子进程执行实际 A64 gadget 入口，从延迟 FP 上下文通过 C++ helper 恢复向量，写入 `x0=42`、更新 guest PC 并返回 syscall 事件。日志为 `a64_bank_check passed=1 event=1 count=2`。当前用例传入事先构造的 gadget 数据流，下一批由真实解码器从软件 MMU 的 guest 指令页生成数据流。 [构建与验证](maintenance.md#构建-ohos-a64-gadget-代码区)

验证 HAP SHA-256 `8cb9b08d8281f5a0236924b411245e7ab39605472914f0bf3a49280557b1ca0a`。包内 ELF SHA-256 `202c1c289cbef4c739e69000913f34cd60b41186811321aebda7f3dc95b8efb0`。

### A64 执行器验收

OHOS 首版宿主能力描述启用 FP、AdvSIMD 和在目标机验证过的 LSE。同一描述供解码器选择 gadget，并由上游 `guest_hwcaps()` 生成 guest 可见的能力。AArch32 和 SME 专用执行路径由构建配置隔离。结果保持上游 A64 解码、代码缓存、同步及异常行为。

2026-11-19，平板上的签名 Native worker 从软件 MMU 取实际 AArch64 指令并完成解码和执行，记录 `a64_executor_check passed=1`。用例覆盖跨页取数和条件分支、写只读页的 fault 与修复后重试、FP 计算及宿主 FPCR/FPSR 恢复、独占写跨执行预算边界及 TLB 失效后的前进性、未启用的 SME 指令返回非法事件、generation 隔离和代码失效后重新解码。真机确认签名 gadget 页为 RX，guest 指令页和解码临时分配为 RW 数据页，并验证了临时区对齐、溢出分配和重置。

干净重放的执行器 ELF 与首个工作副本构建逐字节一致。完整执行器的 27,963 条指向 gadget 的指针表重定位在 RELRO 中。验证 HAP SHA-256 `366989539ad98e28f9c2d2262bb311030b794e2bcffd43a6bacbd150ef1b4b90`，包内 ELF SHA-256 `b2a6f4e9867847a4f3f7b8e5ee6b3fd7c8ada499ff3501bd76dd1c8e86c4cc99`。下一批把已验证的执行器接入内核 C ABI 与 worker 会话。 [构建与验证](maintenance.md#构建并验收-a64-执行器)

### 真实内核装载和首次启动

平板上，签名 worker 的 `verify` 模式装载实际内核 ELF 和 initramfs 并运行 C ABI 用例。第一版包解析了全部 106 个导入，验证了 TLS 和向量回写、写 fault、PC 对齐事件、`rt_sigreturn` 以及停止状态与 eventfd。随后首次冷启动进入 Linux 6.18.60 并完成 `Calibrating delay loop`。切换到 timerfd 时，来自 OHOS 宿主对象的 `timer_delete` 被链接到 Linux 内核同名函数。内核的反汇编和设备堆栈均指向该绑定。

启动计时器的三项操作统一使用 Linux 内核计时器 ID 和 `SYS_timer_*`。动态导入从独立的 libc 计时器函数收敛到 `syscall`。新增宿主对象同名绑定检查，并记录刻意使用 UML 退出、日志和内核格式化函数的调用。 [复现步骤](maintenance.md#构建和装配-uml-shell-worker)

### 无 JIT shell 冷启动验收

2026-11-19 在平板的同一个调试签名 HAP 上完成三轮冷启动。每轮均启动真实 Linux `6.18.60+`，由 initramfs 的 `/init` 启动 BusyBox shell。`/bin/busybox uname -m` 三轮均输出 `aarch64`。`exit 0` 后依次观察到 `UML_SHELL_EXIT=0`、`reboot: Power down`、内核入口返回 `0`、guest 关机类型 `1` 和匹配 PID 的 `signal=0` 退出回调。第二轮从已停止的应用开始，第三轮使用仓库验收脚本。 [真机验收脚本](../app/scripts/check-shell-device.sh)

| 时间（设备本地） | 运行子进程 PID | 解析导入 | 内核返回 / 关机类型 / 退出信号 |
|---|---:|---:|---|
| 23:00:21 | 56093 | 105 | 0 / 1 / 0 |
| 23:00:49 | 56507 | 105 | 0 / 1 / 0 |
| 23:02:04 | 57316 | 105 | 0 / 1 / 0 |

验收包按 Git 提交 `2321669a115148e7c706c8602e18a9fda3f67cce` 装配，内核补丁重放得到源码树 `48b5765971a9bc33a64f26c652c288a75eb7946c`。两份 native ELF 均通过签名、架构和段权限检查。签名 profile 中无 JIT 或可执行内存授权，worker 以已验收的预编译 A64 gadget 执行 guest 指令。包内 initramfs 与所选输入逐字节一致。当前控制台经应用 socket 和日志交互，BusyBox 报告作业控制关闭。

验收 HAP SHA-256 `35cb2cf386de35fc5029823ac72edfcb3509aaa7664d81cca10df80f31fe667c`，包内内核 ELF `80a9309d2528a3e16b9b959571742ad6aec742f720bce731d0a1089652ff40f1`，包内 worker ELF `0cdb16f3e400c30b623b38b9309c64a1388e1f558cb279bbcb87218436013092`，initramfs `50a009d6e820a30271682ccae85efb370324ef9b0b4cd121749c7fcfbc249211`。

### Ubuntu 磁盘 shell 真机验收

2026-11-20 在平板上用同一签名 HAP 完成以下用例。磁盘和 Ubuntu 各使用两个独立 worker 进程，关机均观察到 `reboot: Power down`、内核入口返回 `0`、关机类型 `1` 及子进程 `signal=0`。

| 用例 | 真机结果 |
|---|---|
| 沙箱文件探针 | `passed=1 lock=0 storage=0 punch=0 zero=0`。锁由应用进程持有时禁止写入者取得锁，释放后 worker 可取得锁并完成稀疏读写和同步 |
| `ubd0` 磁盘 POC | BusyBox 挂载 64 MiB GPT 镜像的 `/dev/ubda1`，写入、同步并卸载。第二次冷启动从同一文件读回校验数据 |
| Ubuntu Base 24.04.5 arm64 | 上游 `/init` 打印 `UML_BOOT_SWITCH_ROOT:/usr/local/sbin/uml-init`。Ubuntu Bash 在 `/dev/hvc0` 执行 Ubuntu 命令，确认 `ID=ubuntu`、`aarch64` 和 `/dev/ubda1 ext4`。256 MiB Ubuntu 盘在关机前重新挂载为只读，第二次冷启动读回第一轮写入的数据 |
| BusyBox 回归 | 同一 HAP 用未挂磁盘的启动项从 initramfs 进入 shell，执行 `uname -m` 后正常关机 |

UBD 复用 Kernarium 的嵌入式工作队列和关机排空。Ubuntu 的 `hvc0` 由 Linux HVC 接到现有 OHOS worker socket。构建检查覆盖 110 个实际内核导入、19 个 OHOS 宿主对象的符号绑定和 ELF 装载边界。移除 `.modinfo` 后遗留的 `PT_LOAD` 也纳入 `_end` 的保留范围。包内 A64 gadget 及 27,963 个 RELRO 指针通过检查，调试签名 profile 未含 JIT 或可执行内存 ACL。 [构建和验收命令](maintenance.md#构建-ubuntu-磁盘-shell)

验收包的源码提交为 `b3a87bda6e121e0578499dcf9e4f32b7d2f20a35`。从干净基线重放内核补丁得到树 `9484108fd2ef910112deae48ded6a366baf7b497`。HAP SHA-256 为 `7402c021864af14a4636d85f55f90572d7e128a6c634b239881d54c82922037c`，Ubuntu 磁盘种子压缩包 SHA-256 为 `b07ef38120e51baad8dfb4c9bbcfa91c8686117d04c1df8543a25087ead82c72`。包内磁盘种子和启动 ramdisk 均与构建输入逐字节一致。

### 进程、内存和 PTY 真机回归

2026-11-20 在平板上使用 `app.hackeris.umlminimal` 签名回归包验证 Ulix 共用的 worker 和启动逻辑。`ubuntu-compat.c` 的进程执行和管道、线程同步与 TLS、信号、写时复制与 `mprotect`、PTY 前台进程组与 `SIGWINCH` 五项均通过。PTY 尺寸用例测试 Linux `devpts`，Ulix 窗口尺寸到 `hvc0` 的同步单独验收。 [探针源码](../tools/rootfs/ubuntu-compat.c)

回归工具把 probe 放入 guest 临时文件系统，运行后删除。两轮 Ubuntu 冷启动和 BusyBox 回归通过。应用被关闭后重新启动，从同一块盘读回关闭前已同步的内容，再正常关机。该结果覆盖一次已同步写入的恢复路径。 [设备回归脚本](../app/scripts/check-shell-device.sh)

```sh
mkdir -p .build/compat
cc -std=c11 -O2 -pthread -s tools/rootfs/ubuntu-compat.c -o .build/compat/ubuntu-compat
UML_COMPAT_PROBE="$PWD/.build/compat/ubuntu-compat" \
  bash app/scripts/check-shell-device.sh <设备标识> .build/compat-device ubuntu
```

### Ulix 终端真机验收

2026-11-20 在同一台真机上覆盖安装 `app.hackeris.ulix` 的调试签名 HAP。设备地址变更后核对了设备身份。从 Ulix 窗口启动 Ubuntu，`uname -m` 输出 `aarch64`，`locale charmap` 输出 `UTF-8`，Bash `printf` 输出的 `中文` 正常显示。`dmesg | grep -c setup_one_line` 输出 `0`，确认启动时跳过显式禁用的旧控制台。连续自动输入几条命令时，有一处提示符前出现多余字符，逐条复测未复现。

验收包的源码提交为 `f5ac3cd931b95f7c35e019dc09f84879c9101e51`。从干净基线重放内核补丁得到树 `fc91a5487d5cc27d9f50cc2c20ce17e4b274c202`。HAP SHA-256 为 `b24dbb3472b67951b3e4ab8e0c3ffca458114288459f8da909db605fd7faa71c`，签名工具验证了包内全部四个 arm64 原生库。 [Ulix 构建说明](../ulix/README.md)

### 无图形 Ubuntu 系统服务真机验收

2026-11-20 在 2in1 上使用 `app.hackeris.umlminimal` 的 `ubuntu-system` 启动模式。两次冷启动均由上游 `/init` 切到 `/sbin/init`，`systemd` 作为 PID 1 到达 `multi-user.target`。脚本验证 cgroup v2、udevd 处理 `/dev/ubda1` 得到 `ID_FS_TYPE=ext4`、D-Bus 查询及 systemd 临时服务。第一轮通过 Unix socket 把 memfd 从父进程传到子进程，验证了共享映射双向读写。

两轮均以 `systemctl poweroff` 触发系统关机。第一轮写入并同步的随机标记由第二轮从同一个 GPT/ext4 数据盘读回。两轮分别核对 worker PID、`reboot: Power down`、`entry=0 shutdown=1` 和 `signal=0`。`systemd-resolved` 在此配置中启动失败，DNS 和断网恢复随联网批次验收。 [镜像构建与验收](../tools/rootfs/README.md#ubuntu-系统服务验收镜像)

HAP 源码提交 `805e74e`，SHA-256 `bb1c51fbed3b37d65a1f3a35d81ccff3575d0a1e662e68741dd3e0a3c210bdac`。NDK 构建核对了 110 项内核导入、19 个宿主对象的绑定和内核装载边界。Ubuntu 增量包逐份锁定本地安装输入，同盘重启用例使用 512 MiB 系统盘。

### Ubuntu 独立控制与异常恢复

同一台设备上，测试应用通过每个 worker 独有的沙箱 mconsole socket 发起同步、正常重启和关机。核对了 mconsole 应答、systemd 完成退出、内核返回及对应 PID 的 `signal=0`。重启报告 `entry=2 shutdown=3`，重新启动 worker 后读回已写入并同步的标记。正常关机报告 `entry=0 shutdown=1`。

在专用 Ubuntu 系统盘上写入并同步另一个随机标记，再由宿主终止 worker。系统回调报告 `signal=9`。从同一块盘启动新 worker 后观察到 `EXT4-fs (ubda1): recovery complete`，读回同步的数据，随后用管理通道正常关机。验收包源码为 `315aa58`，HAP SHA-256 `7b5a02e35db0f322c1fa51ec5f4fe20b39323c2696e1529bd37e84dce92414d9`。内核重放树 `d417c287b8fcd3d9a0f26a9a6dc11646d79c28f4`，验证了 113 项导入和 20 个宿主对象。 [真机验收脚本](../app/scripts/check-shell-device.sh)

### Ubuntu 联网与同盘重启

2026-11-20 在 2in1 上使用 `app.hackeris.umlminimal` 的联网验收包。Ubuntu 以 systemd 为 PID 1，`eth0` 从 SLiRP 取得 DHCPv4 地址和默认路由，`systemd-resolved` 解析 Ubuntu 软件源。执行 `networkctl down eth0` 后验证 DNS 地址无路由。重新开启 `eth0` 后恢复 DHCP、DNS，使用 APT 的下载工具通过 HTTPS 获取并核对 Ubuntu arm64 `hello` 的固定 SHA-256。APT 安装成功，首次运行输出 `Hello, world!`。

宿主发起同步和正常重启，新 worker 在同一块盘上读回随机标记，重新获取地址和 DNS，再次从软件源下载，并运行此前安装的 `hello`。同一 HAP 复跑了 IPC 和异常退出恢复。强制退出报告 `signal=9`，随后启动报告 ext4 journal `recovery complete`，读回已同步的标记并正常关机。此次断开与恢复发生在 guest 网卡，HarmonyOS 宿主断网和网络切换仍待真机验证。

同包通过 BusyBox 冷启动及关机、原有 Ubuntu Shell 两轮同盘读回，以及进程和管道、信号、线程/TLS、私有写时复制和 PTY 作业控制探针。

验收包源码为 `8a4e8a124a3fb46482ae6ffb1b5735593b80e8de`，HAP SHA-256 为 `cc04ce7b1f0474d2b2d44584c2ee42cd81f128683735784ed551384b9243fbce`。内核重放树保持 `d417c287b8fcd3d9a0f26a9a6dc11646d79c28f4`，联网配置核对了 117 项实际导入和 20 个宿主对象。签名工具验证了 8 个 arm64 原生库。worker 的新增动态依赖为 NDK 的 `libnet_connection.so`。网络依赖为静态构建，PCRE2 禁用了 JIT，调试 Profile 中无 JIT 或可执行内存授权。 [联网构建与验收脚本](../tools/rootfs/README.md#ubuntu-联网验收镜像)

### 宿主端口映射

ULix 会话接受宿主监听端口到 guest 的 TCP/UDP 映射，每条格式为 `[tcp:|udp:][HOSTADDR:]HOSTPORT-[GUESTADDR:]GUESTPORT`。省略地址时只写端口，例如 `18000-8000`；指定地址时写 `0.0.0.0:18000-10.0.2.15:8000`。宿主地址默认 `127.0.0.1`，guest 地址默认 DHCP 租约 `10.0.2.15`；需要局域网访问时显式写 `0.0.0.0`。映射在 guest 网卡打开前注册到 SLiRP，guest 重启后随网络实例重建。每个会话最多 16 条，每条少于 128 字节；应用不能监听 1024 以下端口。绑定 `0.0.0.0` 的入站连接受设备防火墙和 Wi-Fi 隔离影响。

终端菜单的「端口映射」编辑并持久化映射，下一次启动生效；当前面板只填宿主端口和 guest 端口，地址保持默认值（宿主 `127.0.0.1`，guest 为 DHCP 租约）。从 PC 通过 `hdc fport` 访问时，宿主的 `127.0.0.1` 映射即可用，无需绑定局域网地址。

### 专用磁盘满盘验收

在 2in1 上用 `disk` 模式启动 BusyBox，只填充专用的 64 MiB GPT/ext4 测试盘。写入收到 `No space left on device`。用例释放测试文件、同步第二次写入并读回，同时再次验证原有文件。正常关机后从同一块盘启动，读回写入阶段的随机标记，两轮 worker 均干净退出。宿主 I/O 错误仍需独立注入。 [验收脚本](../app/scripts/check-shell-device.sh)

```sh
UML_OHOS_NETWORK_KERNEL=1 UML_CHECK_GUEST_ENOSPC=1 \
  bash app/scripts/check-shell-device.sh <设备标识> <新日志目录> disk
```

### XComponent 显示探针

启动测试应用时传 `--ps umlDisplay true`。独立 native worker 生成已知的 160×96 BGRA 帧，写入共享文件映射，再用 Unix socket 通知 UI。UI 在收到通知以后才读取只读映射。它用 XComponent 的 Surface ID 获取 NativeWindow，请求并等待 acquire fence，按实际 stride 写入缓冲区，解除映射后提交。Surface 更新或销毁时只处理当前 ID。生产者退出后，UI 仍可用同一帧重绘。

在 2in1 上验证了首次呈现、缩小和 Surface 销毁后重建。日志记录从 1958×1053 缩小到 1061×539，接着换用新的 Surface ID。两张截图均逐像素发现四种预期颜色，重建后的截图也保留了这四种颜色。测试包源码为 `552fc8a`，HAP SHA-256 为 `040a80a0f9277351c0d0401197bdca38b2f96958bc01dbcd4487ce9801099449`。当前测试的是 CPU 写入的固定帧。DRM/Virtio-GPU 扫描输出、连续帧延迟和宿主窗口前后台生命周期另行验证。

Surface 回调参考本地 `sandbox` 的 `7bb4e7691f55c3fcc93b5879336eb8dbf58a01e7` 中 `entry/src/main/ets/pages/GuiWindow.ets` 和 `entry/src/main/cpp/host_wayland/host_wayland_sink.c`。 [OpenHarmony NativeWindow 契约](https://github.com/openharmony/docs/blob/master/en/application-dev/graphics/native-window-guidelines.md)

### Virtio 传输探针

`virtio-poc` 内核配置在 Ubuntu 系统服务配置上启用 `VIRTIO_UML` 和 `VIRTIO_CONSOLE`。重放内核的 `arch/um/drivers/virtio_uml.c` 继续负责设备协商、内存表、队列、IRQ 和失联后的注销。OHOS 补齐 `os_poll`，保持返回就绪 FD 索引或负 errno 的约定。CMake 的 `UML_OHOS_VIRTIO_POC` 选项接入 Kernarium `538de0dddaa0af5779bfbf7bb8e12e0938c3389a` 的 `darwin/device/vhost_user/`。运行时复用其 vhost-user 消息、共享内存映射和队列服务，使用一个独立的回显设备和每个 worker 自有的沙箱 Unix socket。

使用 `kernel/mainline-6.18/build-disk-kernel.sh` 的 `virtio-poc` 配置，按系统服务镜像步骤准备 seed 和 initramfs。NDK worker 选用 `-DUML_OHOS_VIRTIO_POC=ON`，然后按系统服务 HAP 的方式装配。用例要求 `virtio_console` 绑定、两条队列回显、丢失后端以后设备注销且终端无法打开，再关机并核对 socket 目录回收。第二次从同一磁盘启动时重复上述步骤。

在 2in1 上连续两轮通过。Guest 经 `/dev/hvc1` 写入并读回同样的 34 字节，宿主日志记录 `echo_bytes=34`。后端关闭连接后，guest 注销 `virtio-uml.0`，打开原终端失败，基本 shell 和管理通道继续工作。第一轮正常重启，第二轮正常关机。两轮都记录 `backend_cleaned=1` 和 worker `signal=0`。相同 HAP 还通过了 IPC 和强制退出后的 ext4 journal 恢复。

补丁在干净内核基线重放到 `d5a234d65e0f0de2602c11c457b1f56558034d0d`，核对 113 项导入、20 个宿主对象和只读签名装载所需的 ELF 段权限。验收包源码为 `76b9971`，HAP SHA-256 为 `4c8ac137c3ebafe2547067690a83ecd189c4be51b6c2acf261c3dd5d787c4d10`。初轮设备绑定完成后，预先投递的接收缓冲区未被唤醒。回显设备补上完成通知后，沿用同一个内核和 vhost-user 传输完成双向往返。 [vhost-user 协议](https://www.qemu.org/docs/master/interop/vhost-user.html)

```sh
UML_CHECK_VIRTIO=1 UML_SYSTEM_PROBE=<arm64-ipc-probe> \
  bash app/scripts/check-shell-device.sh <设备标识> <新日志目录> ubuntu-system
```

### 阶段 1 边界用例进度

已安装的 Ulix 能启动并执行 shell 命令。焦点从 Ulix 切换到设置窗口并返回期间，记录到同一个 native worker PID。窗口管理器仍把 Ulix 会话报告为 `FOREGROUND`。设备随后出现系统重启确认，返回后的交互和真正的后台恢复用例尚未跑完。

HVC 窗口尺寸用例需记录 UI 的实际行列数、guest `TIOCGWINSZ` 和前台进程的 `SIGWINCH`。宿主 I/O 用例应在专用 UBD 镜像上向单次读写注入 `EIO`，检查 guest 块层和应用收到错误，并确认去掉注入后可继续读写。HarmonyOS 上游网络切换用例需在能独立取回日志的控制通道下，记录宿主默认网络变化，以及同一 guest 内的新连接、DNS 和 HTTPS 恢复。上述用例独立于 guest `eth0` 断开及 ext4 满盘结果。

### Virtio-GPU 2D 连续出帧

`gpu-2d` 复用 Virtio Console POC 的 OHOS vhost-user 服务及 Kernarium `538de0dddaa0af5779bfbf7bb8e12e0938c3389a` 的 `darwin/device/gpu/protocol.hpp`。Guest 经 DRM/KMS 绘制 640×480 的线性 XRGB8888 缓冲区，设备以 CPU 完成 2D 传输并输出一个扫描输出。应用和 worker 用版本化的 Unix socket 消息交接共享 BGRA 帧。UI 确认接收之前，worker 保留原帧。显示仍沿用 XComponent 和 NativeWindow，缩放发生在宿主窗口侧。 [Virtio-GPU 规范](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)

构建机已验证分散的 guest backing 可跨段复制、返回相应 fence ID、未确认时保留前一帧、确认后交付新像素，以及错误范围和释放后资源访问返回错误。Kbuild 核对了 113 项导入、20 个宿主对象和装载段权限。OHOS NDK 构建通过，签名工具验证了 HAP，测试包源码为 `5ff39bbf11f4ea4efe35f98947fc24822423e91b`，SHA-256 为 `376cce7349bc0603b3f751203d4f9f68a45aad48eba46c55f5d6fb68633da890`。

签名包已安装至 2in1。设备锁屏时拒绝启动，DRM 枚举、guest 页翻转、真机截图和在线缩放等待解锁后验证。 [构建与验收](../tools/rootfs/README.md#ubuntu-virtio-gpu-2d-验收)
