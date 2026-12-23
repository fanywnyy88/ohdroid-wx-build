# HarmonyOS UML AArch64 JIT

## 定位

Kernarium 的 AArch64 动态翻译后端运行在 UML 的 HarmonyOS runtime 中，把 AArch64 Linux 用户态指令翻译为宿主 A64 指令。Linux 内核仍由现有 ELF loader 装载，用户态仍受 UML 软件 MMU 管理。Ulix 是首个使用方，覆盖 Alpine 和 Debian 的 Shell 与 Xfce 四个模式。

JIT 后端属于 `runtime/`，与具体产品解耦。下游通过 `UML_OHOS_A64_JIT` 构建选项启用，使用公共的 `CpuEngine`/`ExecutionRequest` 契约和 `UmlWorkerRun` 入口，不新增内核导入或 HAP 调用 ABI。常规 gadget 包仍是默认交付；JIT worker 同时包含 gadget 后端，启动时按可用性和策略选择。内核导入契约一致时，多个下游可以复用同一 JIT worker，各自用应用包名和带 ACL 的 Profile 签名。

SMP 构建（Ulix 默认）为每个配置的 vCPU 创建一个 JIT 执行器，缓存预算按执行器数量拆分。AArch32 JIT 和 SME 不在当前范围：AArch32 配置使用 gadget worker，Ohdroid r28 的 32 位用户态因此固定使用 gadget worker；SME 编译器源码编入，但宿主流式模式入口由桩替代。WineTong 的 x86-64/i386 FEX 和 gadget 构建沿用各自入口。 [Ulix 构建说明](../ulix/README.md#装配-hap) · [AArch32 兼容性](compatibility-parity.md) · [WineTong x86 JIT](winetong-jit.md)

## 实现组成

上游基线是 `kernel/mainline-6.18/kernarium.rev` 锁定的 Kernarium 1.3。该版本的 A64 JIT 采用 v2 编译器。`runtime/kernarium/prepare-source.sh` 在独立目录导出源码并重放本仓库的补丁。 [源码锁定](../kernel/mainline-6.18/kernarium.rev) · [源码准备入口](../runtime/kernarium/prepare-source.sh) · [项目维护指南](maintenance.md)

| 文件 | 作用 |
| --- | --- |
| `runtime/kernarium/a64-jit.cmake` | 以显式源清单构建 `uml_ohos_a64_jit`，链接共享的 `uml_ohos_jit_memory`、`uml_ohos_mmu` 和 `uml_ohos_a64_bank`。A32 编译器与执行器不编入，SME 编译器源文件编入。`jit_semantic_reservation.cpp` 和 `jit_semantic_memory.cpp` 使用 `-march=armv8-a+lse`。 |
| `runtime/kernarium/a64-jit-ohos.patch` | 适配 A32 入口宏、OHOS libc++ 兼容、TLB 与 JIT 入口汇编的 ELF 符号，以及 `JitExecutor::valid()`。 |
| `runtime/kernarium/a64-jit-sme-stubs.cpp` | 替代 `jit_sme_transition.S` 的三条入口。API 26 NDK 的 Clang 15 不能汇编 SME/SVE 指令，目标设备也不报告 SME；意外进入时 trap。 |
| `runtime/memory/jit_memory.cpp` | 可执行内存的唯一实现：匿名 RWX 映射、带 guard page 的 RW 数据区、`writable_alias`、`__builtin___clear_cache` 发布接口，以及 iOS 调试器入口的 unsupported 桩。x86 FEX 与 A64 JIT 共用。构建时传 `UML_OHOS_JIT_MEMORY_DENY=ON` 可让探测固定失败，用于验证回落。 |
| `runtime/session/session_state.cpp` | 每个 carrier 在进入内核前选择 JIT 或 gadget，处理运行时策略、arena 有效性检查和回落日志。 |
| `runtime/session/uml_shell.cpp` | 创建会话前发布 JIT 缓存预算：guest 内存的一半，执行器数量取 `UML_OHOS_SMP_CPU_COUNT`（非 SMP 为 1）。 |
| `runtime/worker/build-a64-jit-worker.sh` | 从固定 Kernarium checkout 准备源码、配置、构建 JIT worker，并断言产物带 JIT 引擎标记。 |
| `runtime/worker/add-jit-permission.py` | 给 staging 的 `module.json5` 加入 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`，由 `stage-execution.sh` 调用。 |
| `runtime/worker/stage-execution.sh` | 统一校验 worker 执行后端、按需加入写代码内存权限并写入执行记录；Ulix、Ohdroid、WineTong 和开发载体的装配入口调用。 |

## 上游适配

| 上游实现 | 当前接法 |
| --- | --- |
| `darwin/cpu/arm64/jit/` 的编译器、发射器、executor、链接和缓存 | 按上游产品源清单编译 A64 部分，补入 `detail/sm0_spill.cpp`。`engine_adapter.cpp` 在 `UML_ARM64_JIT_AARCH32=0` 下移除 A32 入口，`run_aarch32` 返回 fatal；AArch32 配置使用 gadget worker。 |
| `jit_tlb_translate.S` 的 Mach-O 名称与 `.private_extern` | 补丁用 `CSYM`/`JIT_PRIVATE` 生成 ELF 符号，保留 Mach-O 分支和汇编布局断言。`jit_sme_transition.S` 做同样处理，虽然当前不编译。 |
| `cpu/jit_memory/executable_memory.cpp` 的 macOS `MAP_JIT` 和 iOS 调试器区域 | `runtime/memory/jit_memory.cpp` 提供 OHOS 实现：RWX 匿名映射、同地址 `writable_alias`、空 `set_writable`、`__builtin___clear_cache` 发布，`available()` 每进程探测一次。 [上游接口](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/darwin/cpu/jit_memory/executable_memory.hpp) |
| `CpuEngine`、`ExecutionRequest`、`StaticGuestMemory` | `session_state.cpp` 只在 runtime 内部选择 engine；`a64_guest.cpp` 通过 `ExecutionRequest` 传入静态 MMU、地址空间代数、执行预算、中断和单步状态，沿用 `darwin_uml_enter_guest`、寄存器和退出码转换。 [CPU 执行契约](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/darwin/cpu/engine.hpp) · [A64 guest 入口](../runtime/session/a64_guest.cpp) · [MMU 构建](../runtime/kernarium/mmu.cmake) |

OHOS libc++ 不提供 `std::ranges` 算法、`make_unique_for_overwrite`、`make_shared_for_overwrite` 和 `std::atomic_ref`。补丁分别替换为经典算法、`new[]` 构造和 `__atomic_*` builtins，不改变 guest 可见的原子顺序或所有权语义。补丁还新增 `JitExecutor::valid()`：三个可执行 arena 全部映射成功才返回 true，`make_jit_engine` 在失败时返回空指针。

## 运行时设计

### 代码页与发布

代码页由宿主 runtime 独占，写入字节只来自 JIT 发射器。guest RAM 保持宿主不可执行，Linux 内核仍使用 ELF RX 代码段，代码缓存独立于 GPU、共享目录和磁盘。 [宿主内存桥](../runtime/memory/memory_bridge.cpp) · [ELF loader](../runtime/loader/elf_image.c)

可执行页使用 WineTong FEX 已验证的匿名 RWX 映射和带 guard page 的数据区。arena 写入通过同地址 `writable_alias`，写入完成后调用 `__builtin___clear_cache`，再激活块入口和链接记录。每个 carrier 拥有自己的 arena，在退出已生成代码后才复用页。 [Arm 指令缓存同步](https://developer.arm.com/community/arm-community-blogs/b/architectures-and-processors-blog/posts/caches-self-modifying-code-working-with-threads)

代码失效复用 `runtime/memory/memory_bridge.cpp` 的 generation、映射变更和代码失效接口。`mprotect`、`munmap`、同地址重映射、文件别名和 fork/exec 之后，旧代码块和链式跳转不能继续命中；多 carrier 通过共享 MMU 的代码变更序列感知对方的代码写入。 [MMU 检查](../runtime/memory/mmu_check.cpp)

### 引擎选择与策略

每个 carrier 在进入内核前确定引擎，运行中不热切换。worker 进程环境变量 `UML_OHOS_A64_ENGINE` 控制策略：

| 值 | 行为 |
| --- | --- |
| `auto`（默认） | JIT 可用且 arena 映射成功时使用 JIT，否则回落 gadget |
| `jit` | 强制 JIT；预检或构造失败时结束会话，不回落 |
| `gadget` | 强制 gadget，跳过 JIT 探测 |

JIT 可用的条件是 `native_jit_engine_available()` 为真且 `JitExecutor::valid()` 通过。失败原因记录在 hilog 标签 `UMLA64` 的 `UML_A64_ENGINE` 行中。正常的 guest 缺页、信号和未定义指令照常返回 UML，宿主发布失败或其他内部错误按现有错误通道结束会话，保留 guest PC 和已执行副作用。验证回落时构建 worker 加 `UML_OHOS_JIT_MEMORY_DENY=ON`，让内存探测固定失败；Pad 上 debug 包未申请 `ALLOW_WRITABLE_CODE_MEMORY` 仍能映射 RWX，移除权限不能复现 `jit-memory-unavailable`。运行时不依赖 `app.debug`、调试器或 hdc；唯一受限能力是 RWX 可执行内存。若发布 Profile 在强制 ACL 的设备上未授予该权限，引擎回落到 gadget，Shell 和桌面仍可用。

### 缓存预算与 SMP

`uml_shell.cpp` 在创建会话前调用 `set_jit_cache_budget(guest_memory / 2, executors)`，执行器数量取 `UML_OHOS_SMP_CPU_COUNT`。Ulix 默认内核和 worker 为 SMP，`UML_OHOS_SMP_CPUS` 默认为 2；非 SMP 构建为 1。每个 carrier 创建独立的 standalone `JitExecutor`，上游 `JitCacheExecutorLease` 按该数量放行；SMP 下各执行器有独立的代码 arena、块缓存和链接表，共享翻译层按预算余量启用。单执行器的私有缓存上限是 256 MiB。

同一进程内首次发布的预算对后续会话保持有效。执行器数量固定为单个会话的 vCPU 数；同一进程并发运行多个 UML 实例时，超出的 carrier 回落 gadget。当前不使用上游 managed pool，多 carrier 的代码失效和并发翻译发布由共享 MMU 与各执行器的私有缓存处理。

### 回收

JIT 实例和 arena 归会话内的 carrier。停止时先让 carrier 退出并 join，清理翻译、链接和代码映射，再结束会话的 MMU 内存域。缓存只在进程内维护。 [上游 executor adapter](https://github.com/imxieyi/Kernarium/blob/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/darwin/cpu/arm64/jit/engine_adapter.cpp) · [会话生命周期](../runtime/session/uml_shell.cpp)

## 构建和装配

同一份内核和 `vmlinux.contract` 可以输出两套 worker：默认 gadget worker 和传 `-DUML_OHOS_A64_JIT=ON` 的 JIT worker。Ulix 的默认内核 profile 包含 SMP，worker 传 `-DUML_OHOS_SMP_KERNEL=ON -DUML_OHOS_SMP_CPUS=2`。JIT worker 的构建入口：

```bash
bash runtime/worker/build-a64-jit-worker.sh /path/to/Kernarium "$ndk" "$work/a64-jit" \
  -DUML_OHOS_KERNEL_CONTRACT="$work/kernel/vmlinux.contract" \
  -DUML_OHOS_SLIRP_PREFIX="$work/network/prefix" \
  -DUML_OHOS_GPU_2D=ON -DUML_OHOS_VIRTIO_INPUT=ON \
  -DUML_OHOS_VIRTIO_VIRGL_PREFIX="$work/graphics/prefix" \
  -DUML_OHOS_VIRTIO_VENUS=ON -DUML_OHOS_VENUS_NATIVE_BUFFER_IMAGE=ON \
  -DUML_OHOS_ARM64_TBI=ON \
  -DUML_OHOS_SMP_KERNEL=ON -DUML_OHOS_SMP_CPUS=2
```

脚本每次重新准备源码、配置并构建 `uml_shell_worker`，最后断言产物包含 `UML_A64_ENGINE=jit`。默认 worker 不包含 JIT 符号和该标记；stage 以此区分两种包型。

Ulix 装配设置 `ULIX_STAGE_EXECUTION=jit`，公共 `runtime/worker/stage-execution.sh` 核对 worker 后端、给 staging 的 `module.json5` 加入写代码内存权限，并在 staging 根目录写 `ulix-execution.txt`。`gadget` 是默认值，请求与 worker 不符时装配失败。JIT 包在发布分发时使用带 `ALLOW_WRITABLE_CODE_MEMORY` ACL 的 Profile；Pad 上 debug 包不带该 ACL 也能运行 JIT。多个产品复用同一 worker 时，各自完成自己的 Manifest 和签名。 [Ulix 装配入口](../ulix/scripts/stage.sh) · [内核与 worker 配对检查](../kernel/mainline-6.18/check-shell-pair.sh) · [DevEco 调试签名](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/ide-signing-auto)

## 验证边界

构建级检查已覆盖：补丁在固定源码上干净应用；单 vCPU 与 SMP JIT worker 均可构建并包含 JIT 引擎标记；默认 worker 不含 JIT 符号；x86 FEX worker 在共享 `jit_memory` 后仍可构建；strip 后 stage 仍能识别 JIT worker。

2026-11-27 在 MatePad 11.5 S 2025 上的验收：单 vCPU 的 Ubuntu 与 Alpine Shell、单 vCPU 与 SMP=2 的 Ubuntu Xfce 均完成启动并输出 `UML_A64_ENGINE=jit`；SMP=2 的 Ubuntu Shell 由两个 carrier 启动，guest `nproc=2`；用 `UML_OHOS_JIT_MEMORY_DENY` 构建的诊断 worker 记录 `gadget reason=jit-memory-unavailable` 并在 gadget 下完成启动。debug 包移除权限后仍运行 JIT，该设备对 debug 包不按 Profile ACL 拒绝 RWX。release 编译模式（`app.debug=false`）配调试签名、且不申请 JIT 权限/ACL 的包同样运行 JIT；首次测试缺少 UMLA64 日志的原因是 hilog 按进程流控丢弃启动行，执行 `hilog -Q pidoff` 后两行均出现。

以下项目仍需验收：SMP 多 carrier 的代码失效、并发翻译发布和会话生命周期；`mprotect`、`munmap`、重映射、文件别名和 fork/exec 后的旧块失效；长时间负载下的峰值 RSS 和缓存回收；发布 Profile 的 ACL 行为。双后端使用同一 guest 测试集和期望，结果一致后才将 JIT 纳入推荐包型。

AArch32 JIT、SME 执行和上游 managed pool 不在当前实现范围。多 vCPU 的池化执行器复用、跨 carrier 共享翻译和并发失效留待后续验收。上游可复用的测试入口包括 `arm64_jit_executor_paths_tests.cpp`、`arm64_cross_generation_code_change_tests.cpp`、`static_mmu_code_change_tests.cpp` 和 `guest_code_change.cpp`；Apple 启动器替换为现有 OHOS 诊断入口。 [上游测试目录](https://github.com/imxieyi/Kernarium/tree/538de0dddaa0af5779bfbf7bb8e12e0938c3389a/tests) · [现有兼容性流程](compatibility-parity.md)
