# WineTong x86 JIT 验证

WineTong 运行 x86-64 和 i386 用户态。默认 worker 使用预编译 gadget，FEXCore worker 需要单独构建并由具备 JIT 权限的 Profile 签名。两种 worker 共用 `darwin_uml_enter_guest`，从 UML 接过寄存器和地址空间代数，并把 syscall、缺页和中断交回 UML。FEXCore 沿用 Kernarium macOS x86 切片的 JIT 封装、地址空间同步和代码失效逻辑。 [Kernarium 1.3 x86 JIT 封装](https://github.com/imxieyi/Kernarium/blob/andarium-1.3/darwin/runtime/x86_jit_runtime.cpp)

## 调试授权

真机验证使用 DevEco Studio 的自动调试签名获取 `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`。在探针模块的 `module.json5` 声明权限，连接目标设备并生成 HarmonyOS 调试签名；检查 DevEco Managed Profile 包含该权限并覆盖设备后，验签、安装和读取探针输出。发布 ACL 目录的查询属于发布流程，调试验收使用 DevEco 实际签出的 Profile 和平板运行结果。 [DevEco 自动签名与临时 Profile](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/ide-signing-auto/) · [创建 Profile API](https://developer.huawei.com/consumer/cn/doc/app/agc-help-provision-api-apply-provision-0000002271000689/)

## 探针复现

用仓库的独立 HAP 探针检查应用进程内的匿名页执行：先走 RW → RX，再测试申请 RWX 匿名页后切成 RX。每种映射写入后刷新指令缓存，执行返回 37 的小函数，再重写同一页并执行，第二次应返回 73。两种路径在平板和 2in1 的主进程均通过，日志标签为 `WineTongJitProbe`。

```bash
python3 winetong/tests/stage-jit-memory-probe.py /absolute/path/to/new-stage \
  --bundle app.hackeris.winetong
```

安装同包名探针会替换设备上的应用包，试验后覆盖安装完整包。

## 分设备构建

FEXCore 使用 Kernarium 1.3 清单中的 FEX-2611.1（`4f9c1f1e36443d22d7655477e34f51b95b685bf1`），重放上游 67 项补丁，核对 Git tree 为 `5b9c4e6777d65eae9463588eb02a9e85586cfa84`。准备脚本按清单锁定 fmt、xxHash 和 unordered_dense。worker 校验 FEXCore 和 libslirp 构建产物的 Kernarium 版本记录。

```bash
bash runtime/kernarium/prepare-x86-fex.sh "$kernarium" "$fex" "$new_fex_worktree"
```

API 26 NDK 自带的 libc++ 缺少 `<memory_resource>` 和 `std::atomic_ref`。FEXCore worker 使用宿主 Clang 17、OHOS NDK 的 C sysroot 和链接工具，以及交叉编译的 LLVM 19.1.7 静态 libc++、libc++abi 和 libunwind。libc++ 使用 UML FEX worker 私有的 `__uml_fex` ABI 命名空间；切换 ABI 时用同一次构建生成运行库和 FEXCore，再从该产物目录重建 worker。Gadget worker 使用 OHOS NDK 工具链。 [LLVM 19.1.7 固定源码](https://github.com/llvm/llvm-project/tree/cd708029e0b2869e80abe31ddb175f7c35361f90)

```bash
bash runtime/kernarium/build-x86-fex.sh "$kernarium" "$fex" "$llvm_19_1_7" "$ndk" "$new_output"
```

`llvm_19_1_7` 取固定 LLVM 提交的源代码，保留 `runtimes`、`cmake`、`llvm/cmake`、`libcxx`、`libcxxabi` 和 `libunwind`。构建脚本为 OHOS 适配 `getdents` 参数类型、磁盘代码缓存的编译和可执行内存分配钩子，并使用 libc++abi 自带的线程局部对象清理实现。应用通过 `RTLD_NODELETE` 加载 worker。

沿用 [WineTong 构建步骤](../winetong/README.md#构建) 准备内核、SoftFloat、Cephes、SLiRP 和 Venus renderer 前缀。共享 worker 入口准备固定的 Kernarium 源码，再用 FEX 工具链生成 worker。

```bash
bash winetong/scripts/build-worker.sh "$kernarium" "$ndk" "$work/worker-fex" \
  "$work/kernel/vmlinux.contract" "$work/graphics/prefix" "$work/network/prefix" \
  "$work/math/prefix" fex --fex-root="$new_output"
READELF="$ndk/llvm/bin/llvm-readelf" bash winetong/scripts/stage.sh "$work/stage-fex" \
  "$work/kernel/vmlinux" "$work/worker-fex/worker/libuml_shell_worker.so" "$work/media"
```

装配通过公共 `runtime/worker/stage-execution.sh` 把 worker 引擎写入 `x86-engine.txt`；FEX 包同时在清单声明 `ALLOW_WRITABLE_CODE_MEMORY`。FEX 在宿主满足 LSE、LSE2 并允许 RWX 匿名映射时启用，按需在匿名页生成代码，沿 AArch64 指令缓存刷新路径发布新代码，关闭磁盘代码缓存。设备预检失败时，FEX worker 使用自身保留的 gadget 执行路径。启动日志 `UML_X86_ENGINE=fex` 或 `UML_X86_ENGINE=gadget` 表示实际选择。

OHOS FEX worker 从 `AT_HWCAP` 读取 AES、PMULL、SHA1、SHA2 和 CRC32。宿主缺少某项 FEX 所需能力时，FEX 清除 guest CPUID 里相应的 SHA、AES 或 PCLMUL 位；gadget worker 继续使用原有 CPUID 和执行路径。早期 Pad 上的 `libgcrypt.so.20` `SHA1RNDS4` 崩溃即由适配层只传 LSE/LSE2 引起，现已修复。

gadget 引擎的入口只要求宿主具备 FEAT_LSE。FEAT_LSE2（`HWCAP_USCAT`，`ID_AA64MMFR2_EL1.AT==1`）决定两项：具备时，16 字节粒度内的非对齐锁定操作数走独占路径，同一地址空间的各 vCPU 共享翻译体，链接以一次 16 字节存储重定向；不具备时，这类操作数改走进程级 split lock（跨粒度操作数原本就走这条路），每个 vCPU 自持翻译体。x86 内存序靠每个 gadget 退出时的 `dmb ish` 实现，与 LSE2 无关。缺少 LSE2 的宿主因此可以运行，代价是非对齐原子指令更慢、翻译占用更多内存。实现落在 `runtime/kernarium/x86-gadget-host-lse2.patch`；`UML_X86_FORCE_NO_LSE2=1` 让具备该特性的宿主也走这条路径，用于在没有此类设备时测试。应用进程的环境变量由 ability 启动参数写入：`aa start -a EntryAbility -b app.hackeris.winetong --ps force_no_lse2 1`（先 `aa force-stop`，热启动不会重跑 onCreate），之后启动的会话都走无 LSE2 路径；应用日志 `UML_X86_FORCE_NO_LSE2 planted` 和引擎日志 `UMLX86 UML_X86_FORCE_NO_LSE2: unaligned locked operands take the split lock` 都是 WARN 级。启动日志 `UMLX86 host lacks FEAT_LSE2` 是 WARN 级，发布机可见。此前入口把 LSE2 作为必需项，缺少该特性的手机在内核入口前以 `errno=95` 退出，即审核反馈的“Wine 启动失败”。

两种引擎均已通过双位宽文件读写、Wine 桌面启动、记事本运行、悬浮工具条和返回启动器再进入的流程。FEX 的单步拖窗重绘中位数低于 gadget，但桌面启动更慢；连续鼠标拖动和实际呈现帧仍待测量。拖窗异常的当前结论见[拖窗黑块和残影定位](winetong-repaint.md)。
