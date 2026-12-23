# arm64 UML shell initramfs

> UML Minimal 已不再使用 initramfs；当前终端流程从 Alpine 磁盘直启（`app/README.md`）。本目录的 initramfs 和 compat 探针入口保留为历史/内核诊断工具，app 不再调用。

该镜像提供一个真实的 Linux PID 1 和 BusyBox shell。验证时等待 `UML_SHELL_READY`，在控制台输入 `/bin/busybox uname -m` 和 `exit 0`。预期得到 `aarch64` 和 `UML_SHELL_EXIT=0`，随后由 PID 1 请求 Linux 关机。宿主仍需另外确认 guest 关机原因和内核入口正常返回。

构建使用内核 Kbuild 生成的 `usr/gen_init_cpio`，以及锁定 SHA-256 的 Debian arm64 BusyBox 静态包。先按[内核构建说明](../../kernel/mainline-6.18/README.md)生成内核构建目录，然后在主仓库根目录执行以下命令。 [Debian 版本及 SHA-256](https://packages.debian.org/trixie/arm64/busybox-static/download)

```sh
kernel_work="$PWD/.build/kernel/mainline-6.18/$(cat kernel/mainline-6.18/kernarium.rev)"
mkdir -p .build/guest-shell
curl -fL 'https://deb.debian.org/debian/pool/main/b/busybox/busybox-static_1.37.0-6+b9_arm64.deb' \
  -o .build/guest-shell/busybox-static_1.37.0-6+b9_arm64.deb
bash tools/rootfs/build-shell-initramfs.sh \
  "$kernel_work/ohos-host-check/usr/gen_init_cpio" \
  .build/guest-shell/busybox-static_1.37.0-6+b9_arm64.deb \
  .build/guest-shell/initramfs.cpio.gz
```

唤起内核时通过其 `initrd=` 参数传入该文件，并把 `con0` 的输入输出接到宿主控制台。归档内包含 Linux 设备节点元数据，在构建机上生成时不需要 root。

## Ubuntu 系统服务验收镜像

`ubuntu-system` 镜像从 Ubuntu Base 和 `ubuntu-system-debs.tsv` 锁定的 arm64 软件包构建。构建脚本逐份检查 SHA-256，在独立 mount、网络和 PID namespace 内完成本地包安装。测试镜像经上游 `/init` 切到 `/sbin/init`，以 `multi-user.target` 为默认目标，测试登录只接 `hvc0`。

```sh
work="$PWD/.build/ubuntu-system"
busybox=/path/to/busybox-static_1.37.0-6+b9_arm64.deb
base=/path/to/ubuntu-base-24.04.5-base-arm64.tar.gz
linux=/path/to/replayed/ohos-linux
ndk=/path/to/openharmony/native
bash kernel/mainline-6.18/build-disk-kernel.sh "$linux" "$ndk" "$work/kernel" ubuntu-system
bash tools/rootfs/build-guest-disk.sh ubuntu-system "$work/media" "$base" "$busybox" "$work/debs"
bash tools/rootfs/build-shell-initramfs.sh "$work/kernel/usr/gen_init_cpio" "$busybox" \
  "$work/initramfs.cpio.gz" .temp/Kernarium ubuntu-system
cc -std=c11 -O2 -s tools/rootfs/ubuntu-system-ipc.c -o "$work/ubuntu-system-ipc"
```

用 `-DUML_OHOS_SYSTEM_KERNEL=ON` 构建 OHOS worker。`app/scripts/stage-shell.sh` 在原有 Ubuntu Shell 产物后追加系统镜像的 initramfs 和压缩磁盘。签名安装后，以下命令验收 systemd、cgroup v2、udev、D-Bus、FD 传递和共享内存，以及宿主管理通道的同步、关机和重启。异常恢复用例会强制终止一次 worker 并核对 ext4 journal 恢复和同盘读回。测试使用独立的 512 MiB 系统盘。

```sh
UML_SYSTEM_PROBE="$work/ubuntu-system-ipc" \
  bash app/scripts/check-shell-device.sh <设备标识> "$work/device-check" ubuntu-system
```

## Ubuntu 联网验收镜像

`ubuntu-network` 沿用系统服务镜像的包清单和 initramfs，使用独立 GPT/ext4 数据盘。镜像启用 systemd-networkd 的 DHCPv4 和 systemd-resolved。内核沿用 Kernarium 的 Ethernet 驱动，OHOS worker 用其 SLiRP provider 转发 TCP/UDP，使用系统默认网络提供的 IPv4 DNS。源码来自 Kernarium `538de0dddaa0af5779bfbf7bb8e12e0938c3389a` 的 `darwin/device/network/slirp/`、`darwin/platform/descriptor.hpp` 和 `darwin/platform/host_network_path.hpp`。会话接线参照同一提交的 `darwin/device/network/device.cpp`。

```sh
bash kernel/mainline-6.18/build-disk-kernel.sh "$linux" "$ndk" "$work/network-kernel" ubuntu-network
bash tools/rootfs/build-guest-disk.sh ubuntu-network "$work/network-media" "$base" "$busybox" "$work/debs"
bash runtime/kernarium/prepare-source.sh .temp/Kernarium "$work/network-source"
UML_BUILD_JOBS=4 bash runtime/kernarium/build-network-deps.sh .temp/Kernarium "$ndk" "$work/network-deps"
cmake -S app/worker -B "$work/network-worker" \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$work/network-source" -DUML_OHOS_NETWORK_KERNEL=ON \
  -DUML_OHOS_SLIRP_PREFIX="$work/network-deps/prefix" -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/network-worker" --target uml_shell_worker
```

依赖构建使用 Meson、Ninja 和 pkg-config。已验证的版本为 Meson 1.9.1、Ninja 1.13.0。脚本从固定的 Kernarium 提交读取 GLib 和 libslirp 的提交及补丁清单，Meson wrap 校验 PCRE2 和 proxy-libintl 的来源哈希。PCRE2 构建时关闭 JIT。

执行 `app/scripts/stage-shell.sh` 时设置 `UML_OHOS_NETWORK_KERNEL=1`，传入联网内核及 worker，并使用 `$work/network-media/ubuntu-network.img.gz` 作为最后一个参数。签名后用同一个 `ubuntu-system` 启动入口，worker 为联网模式使用独立磁盘文件。验收覆盖 DHCP、DNS、guest 网卡断开和恢复，通过 HTTPS 获取固定哈希的 Ubuntu arm64 `hello` 包并用 APT 安装。第二次启动检查软件包仍可执行。 [Ubuntu hello 软件包元数据](https://packages.ubuntu.com/noble/arm64/hello/download)

```sh
UML_OHOS_NETWORK_KERNEL=1 UML_SYSTEM_PROBE="$work/ubuntu-system-ipc" \
  bash app/scripts/check-shell-device.sh <设备标识> "$work/network-device" ubuntu-system
```

## Ubuntu Virtio-GPU 2D 验收

`gpu-2d` 使用 Ubuntu 系统服务 seed 和 initramfs，worker 以独立磁盘文件启动。Guest 通过 DRM/KMS 分配并绘制两个 640×480 XRGB8888 缓冲区。Virtio-GPU 设备沿用 Kernarium 的 vhost-user 传输与协议声明，提供一个扫描输出。OHOS worker 把扫描输出转换为紧密排列的 BGRA 帧。收到 UI 对当前帧的确认后，worker 才能重用共享缓冲区。

```sh
gpu_work="$PWD/.build/gpu-2d"
mkdir -p "$gpu_work"
bash kernel/mainline-6.18/build-disk-kernel.sh "$linux" "$ndk" "$gpu_work/kernel" gpu-2d
bash runtime/kernarium/prepare-source.sh .temp/Kernarium "$gpu_work/source"
cmake -S app/worker -B "$gpu_work/worker" \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$gpu_work/source" -DUML_OHOS_GPU_2D=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$gpu_work/worker" --target uml_shell_worker
cc -std=c11 -O2 -s -Wl,-z,max-page-size=4096 $(pkg-config --cflags libdrm) \
  tools/rootfs/ubuntu-gpu-2d.c -o "$gpu_work/ubuntu-gpu-2d"
```

最后一条命令在 arm64 Linux 构建机执行，只使用 libdrm 开发包提供的头文件。用系统服务 HAP 的装配方式打包和签名，同时选用 `gpu-2d` 的内核和 worker。启动已解锁的真机后，脚本上传 probe，采集缩放前后截图，并核对画面呈现与 guest 页翻转日志。Probe 运行结束后 guest 继续运行。 [DRM/KMS 缓冲区接口](https://docs.kernel.org/gpu/drm-uapi.html#drm-ioctl-mode-create-dumb)

```sh
UML_GPU_PROBE="$gpu_work/ubuntu-gpu-2d" \
  bash app/scripts/check-shell-device.sh <设备标识> "$gpu_work/device-check" gpu-2d
```
