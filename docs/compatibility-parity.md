# UML 兼容性补充与 Android r28 启动探针

每次离线准备使用 `kernel/mainline-6.18/kernarium.rev` 锁定的 Kernarium 源码。这里记录的历史设备结果来自 `538de0dddaa0af5779bfbf7bb8e12e0938c3389a` 基线，覆盖 Ulix、专用磁盘探针和 Android first-stage。 [开发路线图](development-roadmap.md)

## Linux 兼容性

`tools/rootfs/compat/ltp.tsv` 选取 19 个上游通过的 LTP 用例，覆盖进程、信号、内存、futex、定时器、Unix socket、SysV IPC 和文件系统。准备脚本核对用例、基本 Kconfig 前置项和上游超时，构建脚本从锁定的 LTP 20260529 源码构建 AArch64 静态程序。准备阶段传入与测试 HAP 配对的内核 `.config`，initramfs 在 `/opt/ltp/kernel.config` 提供该文件。

```bash
bash tools/rootfs/compat/prepare-ltp.sh "$kernarium" "$work/kernel/.config" "$work/ltp-plan"
bash tools/rootfs/compat/build-ltp.sh /path/to/ltp-full-20260529.tar.xz "$work/ltp-plan" "$work/ltp"
cc -std=gnu11 -static -O2 -Wall -Wextra -Werror tools/rootfs/compat/hvc-window.c -o "$work/hvc-window"
c++ -std=c++20 -Wall -Wextra -Werror -pthread -Iruntime/session -Iruntime/frontend -Iapp/entry/src/main/cpp \
  tools/rootfs/compat/host-check.cpp runtime/frontend/shell_management.cpp -o "$work/compat-host-check"
"$work/compat-host-check"
```

Ubuntu 系统盘上的 `/tmp` 也占用 ext4 空间，LTP 的 `rename01` 要创建 300 MiB loop 镜像，完整套件在专用 tmpfs 中运行：

```sh
workdir=$(mktemp -d /run/uml-ltp.XXXXXX)
mount -t tmpfs -o size=340m tmpfs "$workdir" || exit 1
TMPDIR="$workdir" LTP_SINGLE_FS_TYPE=tmpfs /opt/ltp/run-ltp
result=$?
umount "$workdir" && rmdir "$workdir"
test "$result" -eq 0
```

HVC 用例在 Ulix 前台运行 `hvc-window`，比较输出与 xterm 行列，拖动窗口后等待 `ULIX_HVC_RESIZED`。行列经 worker 的 mconsole 传递，guest 用 Linux HVC 接口更新 tty 并向进程发送 `SIGWINCH`。UBD 用例用 `-DUML_OHOS_DISK_EIO_PROBE=ON` 构建 worker，在专用磁盘 inode 的 512 KiB 偏移触发一次 `EIO`，验证首次写失败、第二次写成功且内容一致。

### cgroup 与 8 GiB 兼容性盘

Ubuntu 系统配置沿用 Kernarium 的块 I/O、CPU 分组、CFS 带宽和 CPU 记账选项。guest 以 root 运行 `check-cgroup-v2`，通过 systemd 临时服务核对 CPU、内存和进程数限额并写入 ext4，确认服务 cgroup 的 `io.stat` 记录写入。启用 cgroup 选项后公布 `cpu io memory pids`。cpuset 随 SMP 批次验证。

`ubuntu-compat` 生成 Ubuntu 24.04.5 GPT/ext4 稀疏盘，容量从 `tools/rootfs/compat/ubuntu-disk-mib` 读取。8 GiB 盘在 guest 中枚举 16,777,216 个 512 字节扇区，根分区约 7.6 GiB 可用；构建机样本占用约 150 MiB，gzip 种子约 49 MiB。完整 AArch32 guest 测试需要 guest 内的 `python3` 和 `binutils`。

```bash
bash tools/rootfs/build-guest-disk.sh ubuntu-compat "$work/ubuntu-compat" \
  "$ubuntu_base" "$busybox_deb" "$ubuntu_system_debs"
cmake -S app/worker -B "$work/a32-worker" -DUML_OHOS_COMPAT_DISK=ON
cmake --build "$work/a32-worker" --target uml_shell_worker
```

当前状态：19 项 LTP 在 8 GiB 签名真机包全部返回 0；cgroup v1 `blkio`、`cpu`、`cpuset` 和 v2 内存、冻结用例通过；EIO 与满盘恢复用例通过。

## Virtio 传输

`runtime/virtio/tests/check.sh` 同时运行设备回调测试和传输测试。传输测试用固定 Kernarium 的 split-ring 前端夹具，在同一进程启动 OHOS 的 GPU、键盘和鼠标三个后端。各设备有独立平台 ID、Unix socket 和队列。测试经真实 vhost-user 配置请求和 `SCM_RIGHTS` 发布共享内存，验证 kick/call、GPU 帧与应用应答、键盘按下、鼠标位移以及断开后的 socket 回收。

```bash
bash runtime/kernarium/prepare-source.sh "$kernarium" "$work/source"
bash runtime/virtio/tests/check.sh "$work/source" "$work/virtio-check"
```

## 无 JIT AArch32

`-DUML_OHOS_AARCH32=ON` 构建独立实验 worker，复用同一提交的 A32/T32 解码、指令语义、gadget、compat 寄存器桥和 HWCAP 推导。签名布局检查覆盖 A32 bank、cold、veneer 和 RELRO 表。产品 Ulix 继续使用默认 A64 worker。

```bash
cmake -S app/worker -B "$work/a32-worker" \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$work/source" -DUML_OHOS_AARCH32=ON -DUML_OHOS_SYSTEM_KERNEL=ON
cmake --build "$work/a32-worker" --target uml_shell_worker
python3 -B runtime/kernarium/check-a64-bank.py "$work/source" "$ndk/llvm/bin/llvm-readobj" \
  "$work/a32-worker/libuml_shell_worker.so" --aarch32
bash tools/rootfs/compat/build-arm-thumb.sh "$ndk" "$work/arm-thumb"
```

完整 guest 驱动复用固定 Kernarium 的 `aarch32_guest_probe.py` 和 `aarch64_dirty.s`，执行器确认预期在线 CPU 数并核对零失败汇总。单 vCPU 首轮为 318 通过、1 失败（SWP token 交错），复跑 319 项通过；两个 vCPU 连续两轮各 320 项通过，四个 vCPU 通过 322 项，SWP/SWPB token 交错和 A64/A32 独占指令切换均通过。

## x86-64 与 i386 Linux ABI

单独的 initramfs 从 WineTong 镜像构建产物取用 amd64 BusyBox。探针在 x86-64 长模式中用 `int 0x80` 调用 i386 `write`，要求内核只使用参数的低 32 位并保留完整参数寄存器；同一源码编成 i386 ELF32 验证装载和 syscall。TLS 探针分别用 `ARCH_SET_FS` 和 `CLONE_SETTLS` 安装独立的 64 位基址，再更新旧选择子对应的 `set_thread_area` 描述符；两条路径均须清零选择子并保留 `FS:0x10`。全部通过时输出 `UML_X86_LINUX_ABI=pass`。

```bash
bash tools/rootfs/compat/build-x86-abi-initramfs.sh "$ndk" "$work/kernel/usr/gen_init_cpio" \
  "$work/media/ramdisk/busybox" "$work/x86-abi.cpio.gz"
```

专用 initramfs 需要支持 x86 切片启动的诊断载体。目前的 UML Minimal 装配入口用于 arm64 Alpine 磁盘。 [UML Minimal 构建说明](../app/README.md)

历史结果中，x86-64 和 i386 签名探针连续冷启动三次，每次通过上游 56 项异常用例以及 `int 0x80` 和 i386 ELF 用例。长 `REP` 指令期间定时信号最长间隔 1–3 ms。

## Android r28 first-stage

r28 归档包含 ABI 26 的 Darwin 内核。OHOS first-stage 内核来自锁定的 6.18 基线和 OHOS overlay，按当前桥接 ABI 构建。离线验证覆盖归档、系统盘、七个 GPT 分区、五个 EROFS 签名和 `init_boot` ramdisk。

r28 介质由 Ohdroid 的构建入口准备。`ohdroid/guest/android/prepare-media.py` 校验归档、系统盘、GPT 分区和 ramdisk；`ohdroid/scripts/build-android.sh` 继续构建 first-stage 内核、gadget worker 和 HAP。UMLMinimal 不再单独执行 Android 配方，验收直接使用 Ohdroid 生成的介质产物。 [Ohdroid 构建](../ohdroid/README.md)

Ohdroid 的 first-stage 内核编入 EROFS/Zstd、Binder/BinderFS、SELinux、seccomp 和 guest virtio-vsock；ADB 目标是 vsock 5555，worker 保留认证并关闭 TCP 入口。系统盘在安装后推送到应用文件目录，数据盘由 HAP 内的稀疏种子创建。

当前状态：内核识别系统盘 7 个分区和数据盘 3 个分区，Android 挂载 5 个只读 EROFS 分区、切换 `/system`、加载 SELinux 策略并进入 second-stage init。`/metadata` 对空数据盘报 ext4 超级块无效，尚未验证 `/data` 格式化和写入；`SetupCgroups` 缺少 `blkio`，随后 `apexd-bootstrap` 无法创建进程组，Android guest 自行退出。两项按 r28 存储和 cgroup 契约继续对齐。 [r28 存储契约](https://github.com/imxieyi/Kernarium/blob/1.0b15-release/android/lineage-24/README.md#static-disk-and-boot-contract)
