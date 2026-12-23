# Linux 6.18 arm64 OHOS 内核

Kernarium 的上游身份由 `kernarium.rev` 锁定。先按[维护与构建指南](../../docs/maintenance.md#准备当前内核基线)准备并验证 Darwin UML 源码基线。本项目的 OHOS 变更保存在 `ohos-patches/series.tsv` 中，按顺序应用到基线的独立工作树。

## 重放和编译检查

以下命令以已有的 `.temp/Kernarium` 为参考 checkout，从项目根目录执行。首次重放使用新的验证工作树和输出目录。

```sh
kernel_work="$PWD/.build/kernel/mainline-6.18/$(cat kernel/mainline-6.18/kernarium.rev)"
git -C "$kernel_work/linux" worktree add --detach "$kernel_work/linux-ohos-check" codex/linux-6.18-darwin
python3 -B .temp/Kernarium/scripts/patch_series.py apply \
  --repo "$kernel_work/linux-ohos-check" \
  --series-dir kernel/mainline-6.18/ohos-patches \
  --expect-tree "$(awk '$1 == "tree" { print $2 }' kernel/mainline-6.18/ohos-patches/series.tsv)"
bash kernel/mainline-6.18/check-host-objects.sh \
  "$kernel_work/linux-ohos-check" /path/to/openharmony/native "$kernel_work/ohos-host-check"
```

构建机使用 `HOSTCC` 编译 Kconfig 等工具，当前验证使用 `cc`。目标编译器由 NDK 的 LLVM 工具链提供，只有宿主对象的编译目标和 sysroot 指向 OHOS。命令在专用输出目录内将 `ohos-shell.config` 作为 `allnoconfig` 的输入，验证 shell 配置所需的实际 Kbuild 对象。预期完成以下结果。

- 生成 arm64 UML 配置和寄存器偏移。Kernarium 1.3 的桥接 ABI 为 30，保持 272 字节的通用寄存器帧，在完整桥接寄存器前缀中加入 PACGA 密钥槽。
- `arch/um/os-OHOS/clock.o` 是 AArch64 ELF，定义 `os_persistent_clock_emulation`、`os_nsecs` 并调用 OHOS libc 的 `clock_gettime`。
- `arch/um/os-OHOS/memory.o` 通过已有桥接 ABI 请求物理 backing 并转发映射、保护和解除映射。`arch/um/kernel/physmem.o` 将初始 RAM 映射为读写数据。
- `arch/arm64/um/registers.o` 由 freestanding 内核编译路径生成。

- `arch/um/kernel/skas/mmu_darwin.o` 来自两个嵌入式宿主共用的进程内 MMU。OHOS 的故障恢复通过 `fault_context.o` 改写 OHOS AArch64 信号帧的 PC。
- `arch/um/os-OHOS/main.o` 提供 ELF 入口，`file.o`、`util.o` 和 `umid.o` 提供启动及文件接口。构建主机上的接口检查直接编译入口和文件源码，用 POSIX 夹具覆盖短读写、EINTR、EOF、FD 传递与超额 FD 回收，并核对入口清理顺序。
- AArch64 构建主机用实际的 `setjmp.S`、`carrier.o` 对应源码和事件代码验证任务栈切换、信号栈上的 fault 恢复、启动 timer 到 timerfd 的迁移、IRQ 和时钟同时就绪、应答关机及外部停止唤醒。

```sh
bash kernel/mainline-6.18/check-ohos-host-lifecycle.sh "$kernel_work/linux-ohos-check" "$kernel_work/ohos-host-check"
```

### 生成并检查内核 ELF

对象检查会在专用输出目录生成 `.config`。使用同一源码树、输出目录和 NDK 进行链接。

```sh
ndk=/path/to/openharmony/native
kernel_work="$PWD/.build/kernel/mainline-6.18/$(cat kernel/mainline-6.18/kernarium.rev)"
output="$kernel_work/ohos-host-check"
make -C "$kernel_work/linux-ohos-check" O="$output" \
  ARCH=um SUBARCH=arm64 UML_HOST_OS=OHOS "UML_OHOS_SYSROOT=$ndk/sysroot" \
  "LLVM=$ndk/llvm/bin/" HOSTCC=cc vmlinux
"$ndk/llvm/bin/llvm-readelf" -hWlrd "$output/vmlinux"
READELF="$ndk/llvm/bin/llvm-readelf" bash kernel/mainline-6.18/check-shell-imports.sh "$output/vmlinux" "$ndk/sysroot/usr/lib/aarch64-linux-ohos/libc.so"
```

当前能链接 arm64 ET_DYN 内核。非零 ELF 入口指向 OHOS 的 `main`。进入真实内核前仍需接通软件 MMU、gadget 和运行时桥接，启动和关机验收见[开发路线](../../docs/development-roadmap.md)。

将编好的 OHOS 对象接入签名 HAP 时，可用以下命令生成测试库。把库加入测试模块的 `libs/arm64-v8a`，调用 `libuml_carrier_check.so:UmlPocCarrierMain`。默认验证 guest 退出，传入 `stop` 验证外部停止。每个用例从新加载的库开始，检查 `UMLPoC` 日志中的 `carrier_check passed=1`。

```sh
bash kernel/mainline-6.18/build-ohos-carrier-probe.sh "$kernel_work/linux-ohos-check" "$output" "$ndk" "$output/libuml_carrier_check.so"
```
