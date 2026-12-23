# OHOS UML 的 SMP 迁移分析

> 本文的 x86/SMP 诊断通过 UML Minimal 旧 initramfs 入口运行；该入口已退役，相关命令不再适用。本文保留为 SMP 迁移和内核基线记录。

参考 Kernarium `538de0dddaa0af5779bfbf7bb8e12e0938c3389a` 的 Linux 6.18 快照、AArch64 内核和独立 x86-64 用户态切片。单核真机结果作为 SMP 开发的回归基线。AArch64 的 SMP 验收使用 `ubuntu-network-smp` 诊断配置和无 JIT 的执行器。 [内核清单](../kernel/mainline-6.18/ohos-patches/series.tsv) · [x86 清单](../kernel/mainline-6.18/x86_64/series.tsv) · [单核验收](compatibility-parity.md#无-jit-aarch32)

## 可复用实现与 OHOS 差距

| 路径 | Kernarium 行为 | OHOS 需要的改动与依据 |
|---|---|---|
| 启动与 vCPU 生命周期 | `arch/um/kernel/smp.c` 通过 `os_init_smp()`、`os_start_cpu_thread()` 和状态字唤醒启动 vCPU。`arch/um/os-Darwin/smp.c` 为每 CPU 管理 pthread、CPU 身份、内核栈切换和回收 | OHOS 的 `carrier.c` 只有一个 `carrier`、`carrier_tid` 和返回上下文，`os-OHOS/Makefile` 没有 SMP 后端。保留 Linux CPU 启动状态机，为每 vCPU 分配线程、TLS 身份、信号栈和退出状态。应用内会话等待所有线程退出后再恢复进程级信号处理和释放映像 |
| 每 CPU 定时器 | `arch/um/kernel/time.c` 按 CPU 注册 clockevent，Darwin 为每 CPU 保存 one-shot deadline，并在 idle 等待或 busy poll 时交付 | OHOS `time.c` 的 `set_timer()` 拒绝非零 CPU，`timer_fd` 和 bootstrap 定时状态是全局单份。CPU 0 保持启动定时器，进入协作模式后每 vCPU 独立拥有 timerfd、到期状态和清理路径。保留已验证的 100 Hz 基频、高精度定时器和 idle tick 抑制 |
| IPI 与宿主设备中断 | `arch/um/kernel/smp.c` 分发 reschedule、call-function、STOP 和 irq-work。Darwin 对每个目标 CPU 合并唤醒，idle 等待和 guest 执行边界均处理 pending vector | 为 OHOS 实现 `os_send_ipi()`、`os_raise_local_ipi()` 和目标 CPU 的合并唤醒。初版可用非阻塞 eventfd 配合原子 pending 位，按 Linux IRQ 状态交付。OHOS `irq.c` 的 epoll 与 `pending[64]` 先保持单一消费线程，避免多个 vCPU 覆盖结果或重复交付。跨 CPU 的 call-function 等待路径也需能取得进展 |
| 信号与 fault 所有权 | Darwin 区分 carrier 自己的同步 fault 和异步唤醒，并维护线程本地 CPU 身份、逻辑 IRQ 状态和故障上下文 | OHOS `signal.c` 全局持有 `signal_stack`、`irqs_enabled` 和 `signal_depth`。进程级 handler 由会话安装一次，各 carrier 单独管理 `sigaltstack` 和 mask，并按所属 CPU 转发 `ucontext`。界面线程及其他 App 线程继续使用原有信号处理路径 |
| 用户态执行和内存 | 公共 `arch/um/kernel/skas/mmu_darwin.c` 维护地址空间代际与页表同步。Kernarium 已实现并行映射重放、fork 写保护同步及跨物理页别名的代码失效 | A64/A32 与 x86 的 OHOS guest 入口都写入 `SessionState::registers`，x86 另有会话共享的 executor。必须先拆分每 vCPU 的寄存器暂存和执行器可变状态，再允许并行进入 guest。复用 `memory_bridge.cpp` 的 generation、batch、walker lock 和按 frame 失效接口。验证写保护发布、旧翻译淘汰及地址空间回收与远端执行之间的顺序 |

复用内核主题以实际重放树为准。定位入口包括 `fca8f395c`（SMP timer 和中断核心）、`c25e52449`（Darwin 宿主服务）、`9a0292b84`（协作进展）、`1cbba9318`（并行用户映射）、`fea91c86e`（内核 TLB 刷新）和 `3aa6ae5d2`（fork 刷新范围）。OHOS 现有 `406da6f3e` 的单 carrier 层和后续进程内信号作用域补丁是宿主改动起点。 [OHOS 补丁顺序和来源](../kernel/mainline-6.18/ohos-patches/series.tsv) · [会话状态](../runtime/session/session_state.h) · [内存桥](../runtime/memory/memory_bridge.cpp)

## 实现与验收顺序

1. **隔离构建。** 以 AArch64 系统内核建独立 SMP 配置，显式核对 `CONFIG_SMP`、CPU 数量和所有 `arch/um/kernel/smp.c` 宿主导入。先用 `ncpus=1` 跑同一 ARM/AArch32 基线，验证 SMP 构建的映射、定时、信号和回收路径。保持 App 主进程内的执行架构。
2. **两个 vCPU。** 验证两 CPU 在线、两个 runnable 任务实际驻留各自 CPU、每 CPU 定时报警、reschedule/IPI call-function 与 App 停止后的线程回收。重新启动后同样能进入 Shell。跑上游完整 `run_guest_aarch32.py` 的双 vCPU 拓扑，复验 SWP/SWPB token 交错。启用 `CPUSETS` 与 `CPUSETS_V1` 后，用 Linux cgroup 探针验证 r28 所需的 v1 `blkio`、`cpu`、`cpuset` 和 v2 `memory`/freezer。 [AArch32 guest 驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/aarch32/run_guest_aarch32.py) · [cgroup 探针](../tools/rootfs/compat/check-r28-cgroups)
3. **四个 vCPU。** 复用 AArch64 `guest-fork-flush-gadgets`、`guest-code-change-gadgets` 和四核 AArch32 exclusives。核对 COW 隔离、执行权限切换、共享页更新和跨 CPU 代码失效。AArch64 通过后验证 x86 切片独立的 ELF64/i386、fork/COW、代码刷新、页缓存失效和 TSO。十核的 MMU 压力和 x86 异常套件按上游拓扑单独记结果。 [上游 AArch64 及 SMP 用例](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/CMakeLists.txt) · [上游 x86 用例](https://github.com/imxieyi/Kernarium/tree/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/x86_64)

本分析依据固定源码和单核设备验证。SMP 改动的构建、运行和性能数字由上述验收批次产生。

### 已验收的 SMP 构建与单 vCPU 启动

`ubuntu-network-smp` 启用 Linux 的 `SMP`、`CPUSETS` 和 `CPUSETS_V1`。OHOS 此批次只暴露 CPU 0，通过已有 carrier 执行。宿主把本地 IPI 累积为 pending 位，在 guest 返回和协作定时器、idle 边界交付给 Linux 的 `uml_ipi_handler_mask()`。配套 worker 和装配入口使用 `UML_OHOS_SMP_KERNEL` 选入 SMP 的 ELF 导入清单。

```bash
bash kernel/mainline-6.18/build-disk-kernel.sh "$linux" "$ndk" "$work/kernel" ubuntu-network-smp
cmake -S app/worker -B "$work/a32-worker" -DUML_OHOS_SMP_KERNEL=ON
cmake --build "$work/a32-worker" --target uml_shell_worker
# Set UML_OHOS_NETWORK_KERNEL=1 and UML_OHOS_SMP_KERNEL=1 for stage-shell.sh.
```

2026-11-21 签名 UMLMinimal 在平板真机上以 CPU 0 启动。Linux initramfs 的 r28 混合 cgroup 探针通过，记录 `UML_R28_CGROUP_V1_CPUSET=pass` 和退出码 0。Ubuntu 8 GiB 诊断盘复跑 19 项 LTP 和 ARM/Thumb 兼容探针均通过。首批 Kbuild 验收覆盖源码重放、目标绑定及 118 个 ELF 导入。

### 双 vCPU 真机启动与回归

每个 vCPU 由 App 主进程内的一个固定 pthread 运行。CPU 0 消费宿主设备的 epoll 事件。各 CPU 独立管理信号栈、IRQ 屏蔽状态、timerfd、eventfd 和 guest 执行器。发送端通过 pending 位合并 IPI，idle carrier 由 eventfd 唤醒，正在执行 guest 的 carrier 通过序列号检查回到 Linux 中断边界处理 IPI。Linux 任务可按调度规则在两个 vCPU 间迁移。

使用 `-DUML_OHOS_SMP_KERNEL=ON -DUML_OHOS_SMP_CPUS=2` 构建 worker，搭配该批的 `CONFIG_NR_CPUS=2` 内核和 8 GiB Ubuntu 诊断盘。内核 ELF 验证通过 122 个引用的导入，源码重放树与 Linux 主题分支一致。签名 UMLMinimal 在 HarmonyOS 平板启动 Ubuntu 24.04.5，guest 在线列表为 `0-1`。

- 原版 `guest_ipi_wakeup.py 2` 的单环与四环分别完成 4,000 和 16,000 次跨核交接。两个 CPU 的高精度时钟中断、reschedule IPI 和 call-function IPI 计数均增长。 [Kernarium 原版脚本](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/smp/guest_ipi_wakeup.py)
- `run-kernarium-abi-device.sh` 的 `arm-full` 模式传入在线 CPU 数 `2`，完整 AArch32 guest 驱动连续两轮各通过 320 项，覆盖 SWP/SWPB token 交错和两个 CPU 上与 AArch64 任务并行的独占指令。相同内核的 19 项 LTP 全部通过。 [AArch32 真机执行器](../tools/rootfs/compat/run-kernarium-abi-device.sh)
- 签名包用诊断应用的 `abort` 入口停止 Ubuntu 会话。真机上的控制台半关闭未唤醒宿主 watcher，两个方向关闭后由 `POLLHUP` 唤醒，停止事件使两个 CPU 线程退出。核对旧线程均已回收后，在同一 App PID 中启动新的双核 initramfs，r28 混合 cgroup 探针退出 0。 [停止入口](../app/entry/src/main/cpp/shell_control.cpp) · [r28 混合 cgroup 探针](../tools/rootfs/compat/check-r28-cgroups)
- 对继续使用单 vCPU 的 x86 切片复验运行时改动。签名探针通过上游 56 项 x86-64/i386 异常测试、`int 0x80` 和 i386 ELF 装载。 [x86 构建与设备执行](compatibility-parity.md#x86-64-与-i386-linux-abi)

### 四 vCPU 内存与指令缓存回归

四核批次用 `-DUML_OHOS_SMP_KERNEL=ON -DUML_OHOS_SMP_CPUS=4` 启动四个 vCPU。代码更新探针先用 `process_vm_writev()` 写入其他 guest 进程的页，再用 `userfaultfd()` 在远端复制期间验证重映射后的物理页归属。首轮诊断内核的 `process_vm_writev()` 返回 `ENOSYS`，`userfaultfd()` 初始化失败。配置显式启用 `CROSS_MEMORY_ATTACH` 和 `USERFAULTFD`，执行器在启动多进程用例前检查两条系统调用。 [Kernarium 代码更新探针](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/smp/guest_code_change.cpp)

在签名 UMLMinimal 中启动四 vCPU 的 Ubuntu，guest 需有 Python 3。准备脚本从锁定的 Kernarium 提取原始 guest 源码，使用上游编译选项构建静态 AArch64 ELF，并记录来源及哈希。设备执行器核对拓扑 `0-3`，跑原 IPI 脚本、三轮代码更新和两轮 fork/COW，检查返回码与上游汇总。

```bash
bash tools/rootfs/compat/prepare-kernarium-smp.sh "$kernarium" "$ndk" "$work/smp-probes"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" smp \
    "$work/smp-device.log" "$work/smp-probes/smp"
```

2026-11-21 签名包在 HarmonyOS 平板启动四个在线 vCPU。四个固定 CPU 的忙循环在约 4 秒内使用约 4 个宿主核心。补齐两个内存系统调用后，跨核管道测试的 8,000 和 32,000 次交接均通过，代码更新三轮各通过 769 项，fork/COW 两轮通过 1,415 和 1,132 项。同一签名包的完整 AArch32 驱动通过 322 项，选取的 19 项 LTP 全部通过。guest 中的 LTP 配置哈希与本次 Kbuild 的 `.config` 一致。

### CPU 热插拔

沿用 Kernarium 的 CPU 下线状态机。OHOS carrier 保留宿主线程、信号栈和 timerfd，下线后在 futex 上停驻。再次上线时，Linux 在原 carrier 上重新进入 idle task 并注册 clockevent。审查 `um_setup_timer()` 时发现次级 CPU 注册会覆盖 CPU 0 的宿主启动定时器 ID。OHOS 现在仅在 CPU 0 的早期启动阶段创建 POSIX 定时器，其余注册复用并重置对应 CPU 的 timerfd。 [Linux overlay 补丁](../kernel/mainline-6.18/ohos-patches/um-keep-OHOS-bootstrap-timer-private-to-CPU0.patch)

`ubuntu-network-smp` 启用 `HOTPLUG_CPU`。用 `prepare-kernarium-smp.sh` 生成用例后，以 `run-kernarium-abi-device.sh HDC TARGET hotplug HILOG_FILE SMP_PROBE_DIR` 从四核 Ubuntu 运行。按上游循环让 CPU 1 下线、上线五次，每轮核对在线列表及该 CPU 的高精度定时器中断，最后运行原版核间唤醒脚本。CPU 0 保持在线并负责宿主 I/O。 [Kernarium SMP 驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/smp/run_guest_smp.py) · [真机 hotplug 探针](../tools/rootfs/compat/check-cpu-hotplug.py)

2026-11-21 真机五轮通过，每轮重新上线后观察到 CPU 1 的高精度定时器中断增加 6–8 次。上游管道测试分别完成 8,000 和 32,000 次交接，跨核代码更新三轮、fork/COW 两轮和 19 项 LTP 均回归通过。随后让 CPU 1 停驻，用诊断应用的 `abort` 回收会话，确认四个 carrier 均已退出，并在原 App PID 下重新启动 Ubuntu，在线 CPU 恢复为 `0-3`。

### 十 vCPU MMU 压测

`ubuntu-network-smp` 的 `CONFIG_NR_CPUS=64` 与 Kernarium 配置一致。十核验收用 `-DUML_OHOS_SMP_KERNEL=ON -DUML_OHOS_SMP_CPUS=10` 构建 worker，执行器核对实际在线列表为 `0-9`。`prepare-kernarium-smp.sh` 从同一锁定提交提取 `guest_shared_mmap_stress.S` 和 `guest_fork_cow_coherence.cpp`，保持原编译选项。诊断包在 512 MiB 的 Ubuntu guest 中运行无 JIT 的两个 workload，核对各自的退出码和上游成功标记。 [Kernarium MMU 驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/smp/run_guest_mmu_stress.py)

```bash
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" mmu-stress \
    "$work/mmu-device.log" "$work/smp-probes/smp"
```

2026-11-21，允许使用 12 个宿主 CPU 的平板上启动签名诊断包，Ubuntu 报告 `0-9` 在线。共享地址空间映射压测返回 `OK`。fork/COW 压测完成 17,139 次 fork，15,780,504 次更新与最终计数一致，临界区重叠数为 0。两个用例均退出 0，随后 19 项 LTP 和完整 AArch32 驱动的 328 项检查均通过，LTP 读取的配置哈希与本次 Kbuild 一致。

### x86 用户态切片的十核异常回归

`winetong-smp` 将共享 OHOS SMP 配置叠加到 x86-64/i386 切片，复用每 vCPU 的 timerfd、IPI 及执行器状态。worker 使用 `UML_OHOS_X86_GUEST=ON`、`UML_OHOS_SMP_KERNEL=ON` 和 `UML_OHOS_SMP_CPUS=10`。`build-x86-abi-initramfs.sh` 的 `x86-exceptions` 模式要求 guest 为 `x86_64` 且 `0-9` 在线，运行上游原版异常探针。用 `UML_OHOS_SMP_KERNEL=1 bash app/scripts/stage-shell.sh --x86-abi` 装配配对的内核和 worker。 [上游异常执行器](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/x86_64/run_guest_x86_64_exceptions.py)

2026-11-21 的签名诊断包真机通过十核启动、56 项异常检查、`int 0x80` 及 i386 ELF 装载。执行器返回 0，内核通过 112 个 ELF 导入检查。

### x86 用户态切片的四核内存回归

`winetong-smp` 另外开启 `CONFIG_PACKET`，供上游页缓存探针在 guest 回环接口建立 packet ring。`prepare-kernarium-abi.sh` 的 `x86-smp` 选项从锁定的 Kernarium 提取代码更新、fork/COW、fork 刷新和页缓存源码，并调用上游 `build_probes()` 各自的 ELF 目标定义。构建 `UML_OHOS_SMP_CPUS=4` 的 worker，以 `x86-memory` 生成 initramfs，并用设备执行器的 `x86-memory` 模式验证该包。执行器核对拓扑 `0-3`、每个探针的退出码和 verdict，以及内核警告。 [x86 固定输入准备脚本](../tools/rootfs/compat/prepare-kernarium-abi.sh) · [四核 guest 执行器](../tools/rootfs/compat/run-kernarium-x86-memory)

2026-11-21，签名诊断包的 11 次 guest 检查全部返回 0。x86-64 与 i386 的代码更新各通过 6,833 项，两个 ABI 的 fork/COW 均未发现丢失计数或临界区重叠。x86-64 fork 刷新通过 3,794 项。页缓存的 `ring1`、`ring2`、`ring3`、`marks`、`data` 和 `code` 子测通过，7 个可执行页、packet ring 与 AIO 等页标记均符合上游预期。用同一内核镜像配十核 worker 复跑 56 项异常测试及 `int 0x80` 也全部通过。

### x86 宿主页注册与写通知计数

用 `UML_OHOS_X86_ACCOUNTING=ON` 构建四核 x86 worker，以 `x86-accounting` 生成 initramfs。设备执行器对 `bare`、`text`、`rwx`、`data`、`code` 各启动一次，每次只运行一个上游子测，确认返回值和结果行后通过控制台 `abort` 回收会话。worker 在所有 vCPU 退出后将当次的 holder 注册与帧写通知增量写入 `UMLX86`。 [设备执行器](../tools/rootfs/compat/run-kernarium-x86-accounting-device.sh)

2026-11-21 真机每组运行 1,000 次 fork。`bare`、`text`、`rwx` 分别记录 8,695、8,730、9,699 次注册，后两组比 `bare` 多 35 和 1,004，分别满足上游的小于 250 和至少 500。页缓存 `data` 与 `code` 分别记录 0 和 78 次宿主帧写通知，符合上游零次和大于零的断言。 [上游 fork 刷新驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/x86_64/run_guest_x86_64_fork_flush.py) · [上游页缓存驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/x86_64/run_guest_x86_64_page_cache_flush.py)

### x86 TSO 与地址空间共享状态

用 `UML_OHOS_X86_TSO_PROBE=ON` 构建四核 x86 worker，诊断会话采用上游的 1 GiB 内存规模。每个 vCPU 在 x86 用户态入口读取 UML 内核给出的 `DARWIN_UML_DISPATCH_MM_SHARED`。OHOS 按会话、地址空间 generation 记录状态的变化，使用 Kernarium 的 `mm-shared` 记录格式输出到 `UMLX86`。`prepare-kernarium-abi.sh` 的 `x86-tso` 选项按锁定上游编译两个探针，配合同名 initramfs 模式。设备执行器在一次启动中运行两种 ABI 的全部用例，核对原版结果矩阵和 `check_cycle()` 的共享状态判据。 [设备执行器](../tools/rootfs/compat/run-kernarium-x86-tso-device.py) · [上游 TSO 驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/x86_64/run_guest_x86_64_tso_litmus.py)

2026-11-21 的四核签名包在真机报告 1,048,576 KiB guest RAM。x86-64 和 i386 各通过 7 种场景、46 条结果，每条运行 1,000,000 轮。72 条受禁结果检查的计数均为 0。`thread-cycle`、`shm-cycle`、`anon-cycle` 的共享状态记录在两个 ABI 上均符合原版的主任务及子进程判据。

### AArch64 TLB、内核访存和映射权限

用同一份 `ubuntu-network-smp` 内核分别装配双核和四核诊断 worker。`UML_OHOS_1G_DIAGNOSTIC=ON` 让 worker 按 Kernarium 测试使用 1 GiB RAM。每项测试冷启动一次，guest 使用 initramfs 和独立挂载的 `/tmp` tmpfs。探针用固定上游提交的源码与编译选项，在构建机上交给 AArch64 Linux GCC 编译，随包提供对应 glibc 和 C++ 运行库。准备步骤记录原始源码与装入 initramfs 的 ELF 哈希。 [Kernarium 原测试定义](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/CMakeLists.txt#L1067)

```bash
bash tools/rootfs/compat/prepare-kernarium-arm-memory.sh "$kernarium" g++ "$work/probes"
bash tools/rootfs/build-shell-initramfs.sh --arm-memory "$work/probes" \
    "$kernel_out/usr/gen_init_cpio" "$busybox" "$work/arm-memory.cpio.gz"
UML_OHOS_NETWORK_KERNEL=1 UML_OHOS_SMP_KERNEL=1 \
    bash app/scripts/stage-shell.sh --initramfs-only "$work/stage-$cpus" \
    "$kernel_out/vmlinux" "$worker_so" "$work/arm-memory.cpio.gz"
# Build and install the signed package before running its 2- or 4-vCPU group.
bash tools/rootfs/compat/run-kernarium-arm-memory-device.sh \
    "$hdc" "$target" "$cpus" "$work/device-$cpus"
```

诊断 worker 的 CMake 配置使用 `UML_OHOS_AARCH32=ON`、`UML_OHOS_SYSTEM_KERNEL=ON`、`UML_OHOS_NETWORK_KERNEL=ON` 和 `UML_OHOS_SMP_KERNEL=ON`，再按组设置 `UML_OHOS_SMP_CPUS=2` 或 `4`。真机执行器核对在线 CPU 列表、guest RAM、每项退出值、内核日志和会话回收结果。

原版 `userfaultfd` 探针的工作线程用 `UFFDIO_ZEROPAGE` 填页并唤醒缺页线程，返回用户态后才增加已处理计数。双核真机有一次在用户态写入完成后读到 0，紧随其后的检查读到 1。探针改用 `UFFDIO_ZEROPAGE_MODE_DONTWAKE`，递增计数后调用 `UFFDIO_WAKE`，原有系统调用行为和全部计数断言保留。 [探针同步补丁](../tools/rootfs/compat/kernarium-userfaultfd-wake-after-count.patch)

2026-11-21，签名 UMLMinimal 在 HarmonyOS 平板上通过五项验收。双核 TLB 的五种场景各检查 676 页，只写映射通过 18 条检查。四核 fork/COW 在 1,473,800 次系统调用和 1,267 次 fork 中无失败，内存隔离测试的 `io_uring` 固定缓冲区通过，938 次 fork 中子进程页未被父进程写入改变。同步后的双核 `userfaultfd` 探针连续六次冷启动退出 0，每轮通过 16 条检查，普通描述符收到两条内核访存通知，`UFFD_USER_MODE_ONLY` 拒绝内核访存。签名包内核的 `.text`、`.dynsym` 和 `.rela.dyn` 与 122 项导入的 Kbuild 产物一致。

### BPF 解释器和内核与用户态共享内存

SMP 配置启用 `BPF_SYSCALL` 和 `PERF_EVENTS`。Linux 源码已包含 Kernarium 的 BPF 固定回调入口池，BPF JIT 保持关闭。与原版一致，perf 用例打开软件事件。原版回调测试和共享内存探针在同一四核、1 GiB 的 Ubuntu 诊断会话中顺序运行。准备脚本提取固定提交的两份程序及共享内存结果清单。设备执行器保留启动内存记录，核对退出码、完整结果清单和内核告警。guest 页大小为 4 KiB。 [Kernarium BPF 回调测试](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/bpf/bpf_callbacks_probe.py) · [共享内存测试判据](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/kernel/run_guest_shared_memory.py)

使用 `ubuntu-network-smp` 和前一节的四核 worker 配置，加 `UML_OHOS_COMPAT_DISK=ON`。签名诊断包以 `umlShell=ubuntu-system` 启动 8 GiB Ubuntu 测试盘，guest 提供 Python 3 和 `ip`。

```bash
bash tools/rootfs/compat/prepare-kernarium-smp.sh "$kernarium" "$ndk" "$work/probes" shared-memory
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" shared-memory \
    "$work/shared-memory-device.log" "$work/probes/smp"
```

2026-11-21，HarmonyOS 平板上的 AArch64 签名包通过 30 条 BPF 回调检查和 16 条共享内存检查。1,024 个回调入口全部可重新分配。BPF 映射、软件 perf、`PACKET_MMAP` 与 `io_uring` 的结果符合上游判据，`io_uring` 拒绝了无法共享的离散用户页。两轮探针均退出 0，认定通过的复跑保留了启动内存、四核拓扑和会话回收记录。

同一 SMP 配置变更也用于 `winetong-smp`。其内核通过 112 项宿主导入检查，签名诊断包以十个在线 vCPU 启动，复跑通过原有的 56 条 x86-64/i386 异常检查、`int 0x80` 和 i386 ELF 装载。BPF 和共享内存专项的本轮记录来自 AArch64 guest。

### AArch64 的信号、系统调用追踪和 vDSO

沿用 `ubuntu-network-smp` 内核、1 GiB 诊断内存和 8 GiB Ubuntu 测试盘，worker 选 `UML_OHOS_SMP_CPUS=2`。准备脚本提取 Kernarium 固定提交的八份原版探针，采用上游编译参数。动态 ELF 使用 Ubuntu guest 内的 glibc，vDSO 原始接口使用独立的 freestanding ELF。两种程序均检查 AArch64 ELF 头和装载器。guest 为本批测试在 `/tmp` 挂载 tmpfs，依次运行用例后卸载。 [Kernarium ABI 测试定义](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/CMakeLists.txt#L938)

```bash
bash tools/rootfs/compat/prepare-kernarium-arm64-abi.sh "$kernarium" g++ "$work/probes"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" arm64-abi \
    "$work/arm64-abi.log" "$work/probes/guest"
```

Kernarium 的 gadget 执行器默认忽略数据地址的最高字节，宿主向内核报告同一个状态。OHOS 用 worker 构建项 `UML_OHOS_ARM64_TBI` 设置这两个位置。关闭时对同一个内核和 guest 构建单独的 worker，运行同一份 `tagged_addr` 探针的 `--tbi=off`。 [上游 TBI 选择逻辑](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/darwin/runtime/guest_selector.cpp#L34)

```bash
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" arm64-tbi-off \
    "$work/arm64-tbi-off.log" "$work/probes/guest"
```

2026-11-21，默认签名包在 HarmonyOS 平板通过八个原版探针，记录为 `aarch64,0-1`。

| 用例 | 通过结果 |
| --- | --- |
| `ptrace` | PSTATE 写入过滤 11 条，AArch64 和 AArch32 系统调用追踪 87 条 |
| 信号 | 寄存器与重启行为 8 条，信号帧展开及阻塞线程取消 5 条 |
| 地址标记 | 默认 TBI 的 106 条结果符合原版 arm64 判据 |
| vDSO | 独立 ELF 映射、符号和系统调用行为 85 条，Ubuntu glibc 调用路径 14 条 |
| native window 边界 | 用户态映射在边界两侧的解除与重建 10 条 |

同一内核的 TBI 关闭对照包通过 50 条判据。进程和追踪器启用标记地址 ABI 的请求均返回 `EINVAL`。两个签名包各自通过 122 项内核导入检查与会话回收，默认开启 TBI 的 worker 与增加构建开关前的 ELF 哈希一致。

### AArch64 用户字符串和异常栈指针

复用上一节的默认双核签名包和 1 GiB Ubuntu guest。`user-memory` 模式在同一会话中运行原版 `guest-user-strings` 和 `guest-stack-pointer`。两个用例使用上游的 120 秒超时，`/tmp` 使用临时挂载的 tmpfs。 [Kernarium 用户字符串用例](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/kernel/user_strings_probe.py) · [异常栈指针用例](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/kernel/stack_pointer_probe.cpp)

```bash
bash tools/rootfs/compat/prepare-kernarium-arm64-abi.sh "$kernarium" g++ "$work/probes" user-memory
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" user-memory \
    "$work/user-memory-device.log" "$work/probes/guest"
```

2026-11-21，HarmonyOS 平板上的用户字符串用例通过 54 条检查，包括边界、终止符和无法访问的页面。异常栈指针用例在四种取值下分别完成 256 次系统调用和 16 次预期故障的写入。两个探针和宿主会话回收均通过。

### 四核 futex 与进程退出时的共享映射回收

复用 BPF 批次的四核签名包，用 `futex-vmas` 模式传入 Kernarium 固定提交的静态探针。futex 原驱动启动 2 GiB guest，本轮在 1 GiB Ubuntu 中保留原工作负载、95 秒超时和成功判据。共享 VMA 用例沿用 20,000 个映射、10 秒退出上限和 300 秒运行超时。准备脚本记录探针源码、静态 C++ 库和产物的哈希。 [Kernarium futex 驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/futex/run_futex_atomic.py) · [共享 VMA 驱动](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/smp/run_guest_exit_shared_vmas.py)

在 AArch64 Linux 构建机上，`g++` 需提供静态 libstdc++。缺少该库时，可用 `UML_AARCH64_LIBSTDCXX_DIR` 指定含归档的目录。本轮从 Debian 的 `libstdc++-12-dev_12.2.0-14+deb12u1_arm64.deb` 提取归档，核对软件包 SHA-256 `b74b18927037498c10c8c5dd7a0abe132b4d90188ca5d6e899a4f777c6d52a74`。 [Debian 软件包下载与校验](https://packages.debian.org/en/bookworm/arm64/libstdc%2B%2B-12-dev/download)

```bash
bash tools/rootfs/compat/prepare-kernarium-smp.sh "$kernarium" "$ndk" "$work/probes" futex-vmas
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" futex-vmas \
    "$work/futex-vmas-device.log" "$work/probes/smp"
```

2026-11-21，HarmonyOS 平板同一次四核启动通过两个探针。`FUTEX_WAKE_OP` 与用户态原子操作共执行 200,000 次更新，锁争用测试完成 40,000 次 robust PI mutex 获取。20,000 个共享映射全部建立并写入，进程在 273 ms 内完成退出，符合 10 秒上限。两个探针均退出 0，随后测试应用回收会话。诊断内核的 `CONFIG_MAGIC_SYSRQ` 当前关闭，依赖 `sysrq t` 的 nofault 和内核栈回溯用例另行验收。
## 存储与 Virtio-vsock

`ubuntu-network-smp-io` 沿用现有 Linux 补丁序列，启用 Kernarium 存储测试所需的 tracefs 事件和 fs-verity。worker 的 `UML_OHOS_IO_SCRATCH_MIB` 为测试创建稀疏文件，作为隔离的 `/dev/ubdb`，会话正常返回后删除。Ubuntu 仍从 `/dev/ubda` 启动。两个存储测试各用 512 MiB RAM，UBD 用双核和 64 MiB 测试盘，ext4 用四核和 1 GiB 测试盘。两种块大小分别冷启动。

```sh
bash tools/rootfs/compat/prepare-kernarium-arm64-abi.sh \
    "$kernarium" "$aarch64_linux_gxx" "$work/storage-probes" storage
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" ubd-memory \
    "$work/ubd.log" "$work/storage-probes/guest"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" ext4-reclaim-4k \
    "$work/ext4-4k.log" "$work/storage-probes/guest"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" ext4-reclaim-1k \
    "$work/ext4-1k.log" "$work/storage-probes/guest"
```

2026-11-21，签名 UMLMinimal 在 HarmonyOS 平板通过三个用例。UBD 完成 163 次读取、82 次写入、1 次 discard 和 1 次 flush。追踪记录 2,729 个分配事件，其中 56 个来自块层提交，UBD 驱动路径分配为 0，追踪丢失和数据错配均为 0。ext4 分别记录 2,509 次和 2,980 次预分配回收，均无回收路径 NOFAIL 分配。4 KiB 的空闲块保持 66,781，1 KiB 保持 280,464。两轮内容校验及 `e2fsck -fn` 均通过。 [UBD 原版探针](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/kernel/ubd_request_memory_probe.py) · [ext4 原版探针](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/kernel/ext4_prealloc_reclaim_probe.py)

Virtio-vsock 的协议、连接表、credit 流控和 Endpoint 来自同一固定版本的 `darwin/device/vsock/`。OHOS 以独立的读写 epoll 和 eventfd 适配 readiness，使用 `MSG_NOSIGNAL` 处理对端关闭。backend 在 App 进程内运行，使用 App 私有 Unix socket 接入现有 vhost-user。App 内部连接接口由宿主发起，guest CID 为 3。构建时配对 `ubuntu-network-smp-io` 和 `UML_OHOS_VIRTIO_VSOCK=ON`。 [上游 vsock 契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/darwin/device/vsock/README.md)

```sh
bash runtime/kernarium/prepare-source.sh "$kernarium" "$work/kernarium-runtime"
bash runtime/virtio/tests/check.sh "$work/kernarium-runtime" "$work/virtio-check"
bash tools/rootfs/compat/prepare-kernarium-arm64-abi.sh \
    "$kernarium" "$aarch64_linux_gxx" "$work/vsock-probes" vsock
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" vsock \
    "$work/vsock.log" "$work/vsock-probes/guest"
```

真机用双核、512 MiB 的 Ubuntu 诊断 worker，另设 `UML_OHOS_COMPAT_DISK=ON` 和 `UML_OHOS_VSOCK_PROBE=ON`。用例确认 Linux 已绑定设备 19，复用原版 Python guest 服务，逐字节校验双向各 64 MiB，随后检查宿主发送方向半关闭、guest 正常 EOF 及未监听端口返回 `ECONNREFUSED`。连接上限、并发、credit 和 reset 由原版主机单测覆盖。原版真机的双向背压、跨 suspend 和跨 guest reset 场景待单独验收。 [原版 guest 服务及集成用例](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/vsock/run_guest_vsock_stream.py)

## Linux 配置差距

对照 Kernarium 的共享与 Linux 专用片段，检查 OHOS 解析完成的 `.config`。诊断 profile 的结果只覆盖用于验收的内核和 worker。

| 能力 | 当前 OHOS 状态 |
|---|---|
| SMP、`USERFAULTFD`、`CROSS_MEMORY_ATTACH`、`BPF_SYSCALL`、软件 perf | 已在 SMP 诊断 profile 构建和验收。Ulix 候选包编入这些选项，以单在线 vCPU 运行。 |
| tracefs 事件、fs-verity、内存规整、Virtio-vsock | 存储和 vsock 数据面通过 `ubuntu-network-smp-io` 真机诊断。Ulix 候选包编入 fs-verity、内存规整和 guest vsock 协议栈。tracefs 和宿主 vsock 后端仍由诊断包启用。 |
| SysV IPC、RDS、Virtio balloon | Ulix、WineTong 均启用 SysV IPC，并与 Kernarium Linux 一样关闭 RDS 和 Virtio balloon。 |
| NFS、SMB/CIFS、XFS、Btrfs、SCTP | 已在 `ubuntu-linux-parity` 真机通过配置探针，XFS 和 Btrfs 还通过写入与只读重挂载。Ulix 候选包沿用这些选项，NFS/SMB 实际挂载待验收。 |
| `DUMMY`、`MACVLAN`、IPv4 multicast、XFRM、IPv6 RA 路由表 | `ubuntu-linux-parity` 通过原版网络检查。Kernarium Linux 保留单路由表，`accept_ra_rt_table` 设置为 `-1000` 后仍将前缀路由放在主表。 |
| `HARDENED_USERCOPY`、强栈保护、64 KiB VMAP 栈、调度器栈尾校验 | 两条切片的诊断配置已合并并通过各自的真机回归。常规 profile 仍待合并验收。 |
| checkpoint/restore | AArch64 诊断内核通过 `PR_SET_MM_MAP_SIZE`、`KCMP_FILE` 和 PID 游标的接口检查。完整进程镜像的 checkpoint 和恢复待验收。 |
| 页缓存回收与 `PAGE_REPORTING` | 两条诊断切片共用 OHOS 文件 backing。原版 2 GiB 回收用例已在 AArch64 验收，x86 的本轮覆盖为冷启动、代码缓存一致性及 UBD I/O。 |

[Kernarium 共享配置](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/kernel/common/config/darwin-uml.fragment) · [Linux 专用片段](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/kernel/mainline-6.18/config/mainline.fragment) · [页缓存原版判据](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/kernel/run_guest_page_cache_trim.py)

### 内核对齐的顺序和验收

| 批次 | 行为范围 | 通过条件 |
|---|---|---|
| 1. Linux 文件系统和网络 | NFS/SMB、XFS/Btrfs、SCTP、macvlan、multicast、XFRM、IPv6 RA 路由。复验 SysV IPC、RDS 缺席及 Virtio-vsock loopback。 | 构建结果的 `.config` 命中目标配置。签名 AArch64 guest 通过选定的 Kernarium 原版检查。XFS、Btrfs 还须完成挂载、写入及只读重挂载。NFS/SMB 的实际服务端互通单独验收。 |
| 2. 内核加固与进程基础 | strong stack protector、hardened usercopy、64 KiB VMAP 栈、栈尾校验和 checkpoint/restore。 | 对照上游启动、宿主对象和 guest 三条路径。先通过配置探针，再跑用户拷贝、信号、进程和 SMP 回归。checkpoint/restore 按上游与当前内核支持的接口另测。 |
| 3. 切片回归与配置合并 | 将前两批可共享的选项归并到 Linux 配置。按 AArch64 和 x86 切片检查依赖及装载。 | 固定源码双方重放，核对 ELF 和宿主导入，保留每个切片独立真机结果。重复验证 UBD、HVC、冷启动和应用进程内会话回收。 |

每批记录独立的已通过、待验证和上游差异。配置、探针、日志来源和 Git 提交一并登记。转储及 guest 关机场景继续跳过，真机回收使用宿主 abort。

### 第一批 Linux 文件系统和网络

用 `ubuntu-linux-parity` 构建 AArch64 内核，配对双核、512 MiB 的联网诊断 worker。准备脚本从锁定的 Kernarium 提取原版 `kernel_config_probe.cpp`，诊断入口直接调用文件系统、网络和 IPC 相关检查。网络检查在 guest 的独立网络命名空间运行。构建机用 `mkfs.xfs` 和 `mkfs.btrfs` 生成两个稀疏测试镜像，guest 显式分配 loop 设备再挂载本次解包的镜像。

```sh
bash tools/rootfs/compat/prepare-kernarium-arm64-abi.sh \
    "$kernarium" "$aarch64_linux_gxx" "$work/linux-config-probes" linux-config
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" linux-config \
    "$work/linux-config-device.log" "$work/linux-config-probes/guest"
```

2026-11-21，签名 UMLMinimal 在 HarmonyOS 平板通过 16 项原版检查。XFS 和 Btrfs 实际完成写入、重命名和重新挂载后的内容校验。首次用 `mount -o loop` 自动打开 XFS 镜像时，内核打开 `/dev/loop0` 返回 `EBUSY`。同一内核显式绑定后通过两种文件系统的完整用例。当前 `BLK_DEV_WRITE_MOUNTED` 关闭，自动 loop 路径仍待单独核对。内核导入保持 122 项，包内 ELF 的 `.text`、`.dynsym` 和 `.rela.dyn` 与 Kbuild 产物逐段一致。 [Kernarium 配置探针源码](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/kernel/kernel_config_probe.cpp)

### 第二批内核加固与进程基础

`ubuntu-linux-hardening` 基于第一批配置。沿用 Kernarium 的启动阶段 canary 初始化和普通内核对象的强栈保护。OHOS 宿主对象的最后一项栈保护编译选项是 `-fno-stack-protector`。宿主绑定检查核对它们是否引用内核 canary 符号。Kbuild 同时核对实际 64 KiB 栈设置和内核中的 canary 与 hardened usercopy 定义。

签名 UMLMinimal 以四核、1 GiB 的 worker 启动。诊断入口直接调用原版的 `hardening-config` 和 `stack-config`，并在独立的 PID 命名空间验证 `PR_SET_MM_MAP_SIZE`、`KCMP_FILE` 和 `ns_last_pid`。配置检查后运行原版 user strings、stack pointer、signal restart、signal unwind，以及 SMP 和 CPU 热插拔用例。

```sh
bash tools/rootfs/compat/prepare-kernarium-arm64-abi.sh \
    "$kernarium" "$aarch64_linux_gxx" "$work/hardening-probes" linux-hardening
bash tools/rootfs/compat/prepare-kernarium-smp.sh "$kernarium" "$ndk" "$work/smp-probes"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" linux-hardening \
    "$work/hardening-device.log" "$work/hardening-probes/guest"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" smp \
    "$work/smp-device.log" "$work/smp-probes/smp"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" hotplug \
    "$work/hotplug-device.log" "$work/smp-probes/smp"
```

2026-11-21，HarmonyOS 平板验收通过。原版检查确认强栈保护、hardened usercopy、64 KiB VMAP 栈和栈尾校验均开启。进程接口返回 104 字节的映射描述结构，`KCMP_FILE` 正确区分共享及独立的文件描述，设置 PID 游标后首个子进程取得 PID 318。四项用户内存与信号探针均退出 0。四核通过三轮代码更新、两轮 fork 刷新、五次 CPU 1 下线再上线及核间唤醒。签名包保留 122 项宿主导入，内核的 `.text`、`.dynsym` 和 `.rela.dyn` 与 Kbuild 产物一致，测试末尾由宿主 abort 回收会话。

### 第三批双切片配置合并和回归

`ubuntu-linux-hardening` 和 `winetong-linux-hardening` 从构建入口复用同一组 SMP、I/O、page reporting、Linux 文件系统与网络、加固片段。分别叠加 AArch32 或 x86-64/i386 用户态诉求。两条切片以各自固定树核查补丁重放、宿主导入和签名 ELF。常规 Ulix 与 WineTong profile 的合并另做验收。

AArch64 使用双核、512 MiB worker 和 64 MiB 的独立 UBD 复跑原版 UBD 请求内存探针，另以四核、1 GiB worker 复跑下文的 HVC 编号输入。x86-64/i386 采用四核、1 GiB 的 worker 和 64 MiB 的临时 UBD，从 initramfs 冷启动。worker 构建启用 `UML_OHOS_X86_GUEST`、`UML_OHOS_SYSTEM_KERNEL`、`UML_OHOS_NETWORK_KERNEL`、`UML_OHOS_SMP_KERNEL` 和 `UML_OHOS_1G_DIAGNOSTIC`，设 `UML_OHOS_SMP_CPUS=4` 和 `UML_OHOS_IO_SCRATCH_MIB=64`。x86 探针先跑原版异常、跨核代码更新、fork/COW 和页缓存行为，再做 UBD 写入、flush 与读回哈希，并校验 HVC 两轮各 1 MiB 编号流的 SHA-256。

```sh
bash tools/rootfs/compat/prepare-kernarium-abi.sh "$kernarium" "$ndk" "$work/x86-probes" x86-smp
bash tools/rootfs/compat/build-x86-abi-initramfs.sh "$ndk" "$gen_init_cpio" "$busybox_x86" \
    "$work/x86-slice.cpio.gz" "$work/x86-probes/x86" x86-slice
UML_OHOS_NETWORK_KERNEL=1 UML_OHOS_SMP_KERNEL=1 bash app/scripts/stage-shell.sh --x86-abi \
    "$work/x86-stage" "$vmlinux" "$worker_so" "$work/x86-slice.cpio.gz"
bash tools/rootfs/compat/run-kernarium-abi-device.sh "$hdc" "$target" x86-slice "$work/x86-device.log"
```

2026-11-21，双切片源码重放分别得到 ARM64 `70ed496900a487bd79342e5f24b3316f42ee0325` 和 x86 `fdac4ccdb3c287a1b0159c11867841b2bdcdabfb`。Kbuild 验证 122 和 116 项宿主导入，包内内核的 `.text`、`.dynsym` 和 `.rela.dyn` 逐段与构建产物一致。x86 增加的四项导入来自共用网络片段。

- ARM64 两次冷启动分别通过 UBD 与 HVC。UBD 共记录 3,384 个分配事件，其中 58 个来自块层提交，驱动路径分配、追踪丢失及数据错配均为 0。HVC 两轮各收齐 16,384 行，宿主每轮记录 32 次背压，guest 无缺失或乱序。首次 HVC 日志采集退出后，从同一 App PID 继续采集并完成测试。
- x86-64/i386 通过原版异常、跨核代码更新、fork/COW、fork 刷新和页缓存失效用例。独立 UBD 的 256 KiB 写入、flush 和读回一致。HVC 两轮各校验通过 1 MiB 编号流，分别记录 33 和 32 次宿主背压。宿主 abort 后，同一 App PID 启动新 worker，再次运行 x86-64 和 i386 的 `int 0x80` 验证，并完成第二次回收。

## 四核 HVC 控制台输入

采用 Kernarium 原版编号流和 guest reader。HarmonyOS 的 Ubuntu 诊断包使用产品同款 `hvc0`，从普通控制台输入的同一 Unix socket 写入。原版使用 `ttyS0` 的 IRQ 和 unthrottle 路径，OHOS 用例覆盖 HVC 在多核负载下的输入顺序和背压。准备脚本锁定上游 reader 源码和生成后的哈希。 [Kernarium 控制台原版用例](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests/integration/console/run_guest_console_concurrent_input.py)

使用 `ubuntu-network-smp-io` 内核和四核、1 GiB 的 Ubuntu 诊断 worker，启用 `UML_OHOS_1G_DIAGNOSTIC=ON` 和 `UML_OHOS_COMPAT_DISK=ON`。签名包以 `umlShell=ubuntu-system` 启动后运行以下命令。

```sh
bash tools/rootfs/compat/prepare-kernarium-arm64-abi.sh \
    "$kernarium" "$aarch64_linux_gxx" "$work/hvc-probes" hvc-input
bash tools/rootfs/compat/run-kernarium-console-device.sh "$hdc" "$target" \
    "$work/hvc-input.log" "$work/hvc-probes/guest"
```

2026-11-21，签名 UMLMinimal 真机复跑中，两个回合各写入 1,048,576 字节，宿主各记录 32 次 socket 背压。guest reader 固定在 CPU 1，两轮各完整收到 16,384 行，乱序、缺失、损坏均为 0。

## 页缓存回收的宿主前置验证

OHOS 的 RAM 以 App cache 内的匿名化稀疏文件作为 MAP_SHARED backing。扩展 `umlPoc=true` 的 RAM 用例，按 Kernarium page reporting 的最小单位释放 128 KiB。2026-11-21 的签名真机包中，`fallocate(PUNCH_HOLE | KEEP_SIZE)` 释放 131,072 字节，`mincore` 确认范围内没有驻留页，两个保持映射的别名都看到归零。相邻页的哨兵保留，重写回收区后别名看到新写入。 [宿主 RAM 探针](../app/entry/src/main/cpp/poc_ram.cpp)

### 2 GiB guest 内核回归

沿用 Kernarium 的 free-page reporting 和 page-cache trimmer。OHOS 在宿主对象 `os-OHOS/memory.c` 使用现有 `fallocate` 导入，对 Linux page reporting 已隔离的空闲区释放 RAM backing。虚拟地址及 backing 文件大小保持，重新分配后的共享页按需缺页。AArch64 与 x86 的覆盖层从各自固定基线重放。 [OHOS 内核补丁](../kernel/mainline-6.18/ohos-patches/um-release-reported-free-RAM-on-HarmonyOS.patch)

构建 `ubuntu-network-smp-reclaim` 内核，配对 `UML_OHOS_2G_DIAGNOSTIC=ON`、`UML_OHOS_COMPAT_DISK=ON` 和 `UML_OHOS_SMP_CPUS=2` 的 worker。以 `umlShell=ubuntu-system` 启动签名 UMLMinimal 后运行下方脚本。脚本从固定提交载入原版测试，只转换控制台和管理命令的传输。Ubuntu 测试盘里生成一份实写文件供原版碎片用例读取。结束时通过宿主 abort 回收会话。

```sh
python3 -B tools/rootfs/compat/run-kernarium-page-cache-device.py \
    "$hdc" "$target" "$kernarium" "$work/page-cache-device.log"
```

2026-11-21，HarmonyOS 平板通过原版判据。启动时和关闭周期回收后，256 MiB 冷缓存均保持至少 10 秒。首次 `trim once` 裁剪 210,132 KiB，宿主返回 241,408 KiB 的空闲范围，inactive file cache 降到 59,532 KiB。打开周期回收后冷缓存 8 秒回到阈值，192 MiB 的重复读取约有 19 MiB 发生 refault，工作集停止后 25 秒恢复到阈值。碎片用例完成 211 ms 规整，宿主返回 212,096 KiB 的空闲范围，超过原版要求的至少一半裁剪量。未知 trim 命令被拒绝，worker 正常回收。包内内核的 `.text`、`.dynsym` 与 `.rela.dyn` 与 Kbuild 产物一致，沿用 122 项宿主导入。此轮真机结果来自 AArch64 诊断内核，x86 切片验证了源树重放。
