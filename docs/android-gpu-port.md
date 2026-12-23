# UML Linux 原生 GPU 图形栈验证

目标是在 HarmonyOS 的签名 App 进程内提供可持续运行的 UML 原生 GPU 图形栈。Linux guest 的 OpenGL 和 OpenGL ES 经 Virgl，Vulkan 经 Venus，渲染结果通过 guest 的显示系统送到 HarmonyOS 窗口。两者共享 Virtio-GPU 传输，各自协商能力集和资源类型。本文以 Linux DRM/KMS、Wayland 和 X11 作为当前验收入口。

## 宿主探针

UMLMinimal 的调试构建用 pinned virglrenderer 处理一组 Virgl 命令。命令创建 RGBA8 资源和 framebuffer，再逐帧修改颜色。每一帧等自己的 renderer fence 回调后才读回并逐像素核对。另一个用例检查两个共享 EGL 上下文对同一纹理的访问和 GLES fence。探针在 Ability 首次创建时运行，测试桌面 GL 和 GLES 分别冷启动。当前探针覆盖宿主渲染、基本资源和同步。guest DRM、Virtio 队列、KMS 到屏幕的联合验收另需运行 ARM64 UML。

依赖及来源。libepoxy 与 virglrenderer 沿用 Kernarium 1.0b15-release 的提交钉选，构建脚本同时锁下载归档的哈希。OHOS 对 libepoxy 的补丁只选用 SDK 对应的库名。virglrenderer 的原版 GLES/GL 渲染以宿主 EGL 回调供给 context，探针不启用 Venus、GBM 或渲染子进程。测试命令使用该快照的 `src/virgl_hw.h` 和 `src/virgl_protocol.h`，命令顺序参考同 revision 的 `tests/test_virgl_cmd.c` 中的 `virgl_test_clear`。 [Kernarium 依赖清单](https://github.com/imxieyi/Kernarium/blob/1.0b15-release/dependencies/manifest.tsv) · [virglrenderer 源码](https://gitlab.freedesktop.org/virgl/virglrenderer/-/tree/e0a1caf3b147bb26dfe524dbb85ded1177e7e49e)

在构建机用 Meson、Ninja、pkg-config 和带 PyYAML 的 Python 3 构建依赖。下面从仓库根目录运行。设置 `DEVECO_HOME` 为本机 DevEco 命令行工具目录，`UMLMINIMAL_SIGNING_JSON` 为该应用有效的调试签名配置绝对路径。

```bash
toolkit=$(realpath "$DEVECO_HOME")
sdk="$toolkit/sdk/default/openharmony"
work="$PWD/.build/android-host-gpu-probe"
mkdir -p "$work/stage" "$work/tmp"
bash runtime/display/virgl-deps/build-virgl-deps.sh "$sdk/native" "$work/deps"
git archive HEAD app runtime | tar -x -C "$work/stage"
node - "$work" <<'JS'
const fs = require('node:fs');
const work = process.argv[2];
const project = work + '/stage/app';
const modulePath = project + '/entry/build-profile.json5';
const moduleProfile = JSON.parse(fs.readFileSync(modulePath, 'utf8'));
moduleProfile.buildOption.externalNativeOptions.arguments =
  '-DUML_OHOS_HOST_GPU_CHECK=ON -DUML_OHOS_VIRGL_CHECK_PREFIX=' + work + '/deps/prefix';
fs.writeFileSync(modulePath, JSON.stringify(moduleProfile, null, 2));
const appPath = project + '/AppScope/app.json5';
const appProfile = JSON.parse(fs.readFileSync(appPath, 'utf8'));
appProfile.app.appEnvironments = [{name: 'NEED_OPENGL', value: '1'}];
fs.writeFileSync(appPath, JSON.stringify(appProfile, null, 2));
JS
export DEVECO_SDK_HOME="$toolkit/sdk" HVIGORW="$toolkit/bin/hvigorw" TMPDIR="$work/tmp"
project="$work/stage/app"
(cd "$project" && "$toolkit/bin/ohpm" install)
node "$PWD/tools/build-signed.js" "$project" "$UMLMINIMAL_SIGNING_JSON"
hap="$project/entry/build/default/outputs/default/entry-default-signed.hap"
java -jar "$sdk/toolchains/lib/hap-sign-tool.jar" verify-app -inFile "$hap" \
  -outCertChain "$work/chain.cer" -outProfile "$work/profile.p7b"
```

用当前测试设备的调试签名安装。每个模式启动前停止本次的 UMLMinimal 探针进程，按该次 PID 过滤日志。常规 HAP 中的此开关默认关闭。验证原生 GLES 入口时，把 `NEED_OPENGL` 从 staging 项目的 app profile 中省去，单独打包进行比较。 [HarmonyOS OpenGL 配置](https://developer.huawei.com/consumer/en/doc/harmonyos-references/opengl/)

```bash
hdc="$sdk/toolchains/hdc"
target=<诊断 Pad 的 hdc 目标>
"$hdc" -t "$target" install -r "$hap"
for mode in gl gles; do
  "$hdc" -t "$target" shell aa force-stop app.hackeris.umlminimal
  "$hdc" -t "$target" shell aa start -b app.hackeris.umlminimal -a EntryAbility --ps umlHostGpuCheck "$mode"
  pid=$("$hdc" -t "$target" shell pidof app.hackeris.umlminimal | tr -d '\r')
  for attempt in {1..10}; do
    "$hdc" -t "$target" shell hilog -x -P "$pid" -T UmlHostGpu >"$work/device-$mode.log"
    if rg -q 'exit=' "$work/device-$mode.log"; then break; fi
    sleep 1
  done
  rg "VIRGL_FENCED_READBACK_FRAMES=16 api=${mode^^}" "$work/device-$mode.log"
  rg 'exit=0' "$work/device-$mode.log"
done
```

## 2in1 结果

2026-11-23，2in1 设备，API 26，Maleoon 935。调试签名 HAP 的 SHA-256 为 `71a001f14a232d4064ffffaa37cd10b15855ae5f24a75aad56aaaeddef0bbe3f`。使用两次干净进程启动分别得到如下结果。

| 检查 | 结果 |
| --- | --- |
| EGL/GLES 共享纹理和跨上下文 fence | 16 帧通过 |
| Virgl on GLES 3.2 | capset 2 版本 2，16 帧 fence 和像素读回通过 |
| Virgl on OpenGL 4.2 | capset 2 版本 2，16 帧 fence 和像素读回通过 |
| HarmonyOS 桌面 GL | `NEED_OPENGL=1` 启用系统 Mesa 25.0.1 Zink，查询返回 1，创建 4.2 Core context 成功，有 `GL_ARB_buffer_storage`。4.6 context 返回 `EGL_BAD_MATCH` |
| HarmonyOS Vulkan | 枚举到硬件 Vulkan 1.3.309，报告 opaque FD、fence FD、semaphore FD、OHOS native buffer、OHOS external memory。未报告 dma-buf、DRM format modifier、import host pointer |
| EGL buffer 扩展 | 报告 surfaceless context 与 native fence FD，未报告 DMA-BUF image import |

该版本在同一进程混用两种 Virgl provider 的初次试验中第二次初始化失败。正式试验每个进程固定一种 provider，符合运行时单 GPU 实例的选择方式。GLES 模式报告缺少 ARB/KHR robustness，后续需把上下文错误及退出路径纳入验证。

## guest 集成判据

把宿主渲染接入 ARM64 UML 的 GPU vhost-user 端。先检查 guest DRM 协商 VIRGL 并能读到 capset，再由 guest Mesa 在离屏 EGL context 画已知颜色。用 guest fence 状态、宿主渲染完成和像素读回共同验收，最后将结果经单一 KMS 输出送到 HAP。原版 r28 在这条链路上验收 composer、minigbm 和 SurfaceFlinger。桌面 GL 4.2 和 GLES 3.2 的简单读回记录说明它们可以成为 Virgl provider。实际可声明的 guest GL/GLES 级别由 capset、渲染用例和最终 Android 探针共同确定。

Venus 以固定的 guest 协议版本、host-visible shared-memory window、blob 生命周期和显式同步为单独验收项。当前设备提供的 opaque FD 和 OHOS native buffer 路径需要做内存导入、导出、可映射性和同步的端到端验证。以这些结果决定沿用哪段 virglrenderer Venus 共享内存适配。 [Mesa Venus 要求](https://docs.mesa3d.org/drivers/venus.html#requirements)

## ARM64 Linux guest 的第一帧

诊断 worker 用 `UML_OHOS_VIRTIO_VIRGL_PREFIX` 启用 Virtio-GPU VIRGL、capset 1/2 和基本 3D 命令。它在现有 Virtio vhost-user 线程创建 EGL/GLES renderer，将带 fence 的命令交给 vhost-user 延后完成队列。渲染线程通过 timerfd 轮询 renderer，在 fence 退休后回复 guest。ARM64 guest 探针使用系统 Mesa 的 GBM/EGL，从 `renderD128` 编译并运行片元着色器。guest 等待 fence，逐像素验证渲染结果，再从读回像素生成现有 KMS dumb framebuffer，送到 NativeWindow。 [诊断设备](../runtime/virtio/gpu_virgl.cpp) · [guest 探针](../tools/rootfs/virgl-probe/guest.c)

以下命令复用已验签的 UMLMinimal 调试配置和本页宿主探针准备的 `sdk`、`work`、`toolkit`、`UMLMINIMAL_SIGNING_JSON`。准备一个按仓库约定重放 OHOS 补丁的 ARM64 Linux checkout，然后设置 `linux_ohos`。在 ARM64 openEuler 构建机安装带 libdrm、GBM、EGL、GLES 头文件的标准开发包和 Mesa 的 virtio_gpu DRI 模块。介质入口记录构建机 Mesa 包版本、模块哈希和 guest ELF 依赖。 [Linux 基线与 OHOS 重放](../kernel/mainline-6.18/README.md)

```bash
ndk="$sdk/native"
kernarium_ref="$PWD/.temp/Kernarium"
busybox="$work/busybox.arm64.deb"
curl -fL 'https://deb.debian.org/debian/pool/main/b/busybox/busybox-static_1.37.0-6+b9_arm64.deb' -o "$busybox"
bash runtime/kernarium/prepare-source.sh "$kernarium_ref" "$work/source"
bash kernel/mainline-6.18/build-disk-kernel.sh "$linux_ohos" "$ndk" "$work/kernel" gpu-2d
cmake -S app/worker -B "$work/worker" -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" \
  -DOHOS_ARCH=arm64-v8a -DCMAKE_BUILD_TYPE=Release -DUML_KERNARIUM_SOURCE="$work/source" \
  -DUML_OHOS_GPU_2D=ON -DUML_OHOS_VIRTIO_VIRGL_PREFIX="$work/deps/prefix"
cmake --build "$work/worker" --target uml_shell_worker
media="$work/virgl-media"
bash tools/rootfs/virgl-probe/build-media.sh "$busybox" "$work/deps/prefix/include/virgl" "$media"
stage="$work/guest-stage"
bash app/scripts/stage-shell.sh --ubuntu-system-only "$stage" "$work/kernel/vmlinux" \
  "$work/worker/libuml_shell_worker.so" "$media/initramfs.cpio.gz" \
  "$media/initramfs.cpio.gz" "$media/unused-disk.img.gz"
node - "$stage/app/AppScope/app.json5" <<'JS'
const fs = require('node:fs');
const file = process.argv[2];
const profile = JSON.parse(fs.readFileSync(file, 'utf8'));
profile.app.appEnvironments = [{name: 'NEED_OPENGL', value: '1'}];
fs.writeFileSync(file, JSON.stringify(profile, null, 2));
JS
(cd "$stage/app" && "$toolkit/bin/ohpm" install)
node "$PWD/tools/build-signed.js" "$stage/app" "$UMLMINIMAL_SIGNING_JSON"
hap="$stage/app/entry/build/default/outputs/default/entry-default-signed.hap"
java -jar "$sdk/toolchains/lib/hap-sign-tool.jar" verify-app -inFile "$hap" \
  -outCertChain "$work/guest-chain.cer" -outProfile "$work/guest-profile.p7b"
```

```bash
"$hdc" -t "$target" install -r "$hap"
"$hdc" -t "$target" shell aa start -b app.hackeris.umlminimal -a EntryAbility --ps umlShell gpu-2d
pid=$("$hdc" -t "$target" shell pidof app.hackeris.umlminimal | tr -d '\r')
for attempt in {1..20}; do
  "$hdc" -t "$target" shell hilog -x -P "$pid" >"$work/device-guest.log"
  if rg -q 'present surface=.*seq=1 errno=0' "$work/device-guest.log"; then break; fi
  sleep 2
done
rg 'UML_VIRGL_GUEST_RENDERER=virgl|UML_VIRGL_GUEST_SHADER_FENCE_PIXELS=pass|UML_VIRGL_GUEST_SCANOUT=640x480' "$work/device-guest.log"
rg 'present surface=.*seq=1 errno=0' "$work/device-guest.log"
snapshot=/data/local/tmp/uml-virgl-guest-proof.png
"$hdc" -t "$target" shell snapshot_display -t png -f "$snapshot"
"$hdc" -t "$target" file recv "$snapshot" "$work/guest-scanout.png"
```

### 2in1 联合验收

2026-11-23，2in1 设备。调试 HAP 使用 `NEED_OPENGL=1`，SHA-256 `b04d6c245b672575cbbd09af289beb28085f88712b0d140ce73702dfef4c0531`。guest 介质采用 openEuler Mesa 24.0.3。内核重放结果为 `70ed496900a487bd79342e5f24b3316f42ee0325`，ELF 检查通过 113 个内核导入和 20 个 OHOS host 对象。

- HAP PID 20236 内的 UML 线程启动，在首次出帧前枚举了 Virtio GPU。
- guest 报告 `virgl (zink Vulkan 1.3(Maleoon 935 (ARM_PROPRIETARY)))`。着色器提交、fence 和 64 像素核对通过。首帧被 KMS 设置为 640×480，HarmonyOS 日志记录 `seq=1 errno=0`。
- 原图 3120×2080 的 PNG 截图中核对到三块纯色，分别为红 370740、绿 369954、蓝 369252 像素，并核对到白色。显示用帧来自 guest 的 GPU 渲染结果。
- 初次运行时，Linux 将 KMS dumb buffer 关联到 Virgl context，后端在 renderer 的资源表中查不到该缓冲区，返回了 `0x1203`。现在按 Kernarium 的语义接受有效 2D buffer 的关联，缓冲区仍由 2D 设备持有。创建时拒绝 2D 与 3D 重复使用同一个资源 ID。 [Kernarium 1.0b15 实现](https://github.com/imxieyi/Kernarium/blob/93b26e2c51e10bbdc3281841cf634c44306688dd/darwin/device/gpu/virtio_gpu_device.cpp#L1490-L1569)
- 该次历史试验用同步等待验收 fence。

同一设备用上述 guest 介质和修正后的 Virgl worker 复测，KMS 关联错误消失。着色器、fence、像素读回与 NativeWindow 首帧仍通过。复测签名 HAP 的 SHA-256 为 `f775953008f9315db69d30bac06f34effd1b5f84144641878372c699651a937d`。

同一内核、worker 和 guest 媒体在未配置 `NEED_OPENGL` 的签名包上进行了对照。宿主 renderer 和 guest Virtio-GPU 初始化完成，guest Mesa 申请 GLES 3 context 失败。该包的 SHA-256 为 `93b72b94c96a533896dacb50b4a14c3565fd448a25d54fe2be648ba75ed04245`。当前已完成联合验收的是使用 HarmonyOS 系统 Zink 的 2in1 配置。原生 GLES provider 的 guest context 和 capset 仍需单独验证。

### Pad 异步 fence 回归

2026-11-23，诊断 Pad，SLG-W10，API 26。UMLMinimal 调试 HAP SHA-256 为 `1894dd0cee2eee74c368ce1dd33c7cc691baf1c18d2ff16a1fb50e96155c67c4`。ARM64 guest 通过 DRM 从四个 render node 文件分别建立上下文。每轮先提交四个 Virgl 渲染命令，再等待 fence 和逐像素核对读回，16 轮共通过 64 帧。日志标记为 `UML_VIRGL_ASYNC_FRAMES=64 contexts=4`。

Pad 的宿主 renderer 报告 GLES 3.2。随后 guest Mesa 的 `eglCreateContext` 失败，因此上述记录覆盖 Virtio-GPU 渲染提交、异步 fence 和读回。Pad 的 Mesa GLES 路径仍待完成 KMS 首帧验收。构建机用例覆盖同一 ring 的合并退休、不同 context/ring 的隔离、context 销毁、超时、重置和 scanout 通知。 [异步 fence](../runtime/virtio/gpu_fences.cpp) · [guest 持续渲染验证](../tools/rootfs/virgl-probe/guest.c)

现有 2D GPU、Virtio 输入、传输和 vsock 构建机回归通过。正常 Linux 桌面的 2D 构建使用默认配置，ARM64 图形探针通过 CMake 显式引入 Virgl 依赖。

### Pad 上的 Mesa OpenGL ES 和 OpenGL

SLG-W10 Pad 的宿主 EGL 只提供原生 OpenGL ES，`OH_Graphics_QueryGL` 返回 0。原 renderer 在宿主有 12 个 UBO 的情况下，为内部绘制状态保留了一个。Mesa 还要从 Virgl 常量缓冲槽中扣掉普通 uniform 槽，因此 guest 只剩 11 个显式 UBO，无法创建 GLES 3.0 context。新的 renderer 在原生 GLES 的图形着色器阶段最低恰好有 12 个 UBO 时，把内部状态放入普通 uniform，向 guest 提供全部 12 个 UBO，并从普通 uniform 容量扣除内部状态的预算。Pad 上原 capset 的默认 uniform 容量为每着色器阶段 4096 字节，修改后为 3776 字节。 [HarmonyOS OpenGL 能力查询](https://developer.huawei.com/consumer/en/doc/harmonyos-references/opengl/) · [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-gles-sysval-uniforms.patch)

使用当前 worker 构建方式。guest 的 `tools/rootfs/virgl-probe/build-media.sh` 默认请求 GLES，`--gl` 请求桌面 GL。两个用例的顶点和片段着色器均使用 12 个 UBO，逐帧改写最后一个缓冲，等待 GPU fence 后核对全部像素。末帧经 guest DRM/KMS 输出到 HarmonyOS 窗口。 [guest 用例](../tools/rootfs/virgl-probe/guest.c)

2026-11-23，两组签名包在同一 SLG-W10 Pad（Maleoon 920、API 26）测试。原版 openEuler Mesa 24.0.3 分别报告 `OpenGL ES 3.1` 和 `OpenGL 2.1`，渲染器均为 `virgl (Maleoon 920)`。两组各通过 16 帧着色器、fence 和像素检查，以及四 context 的 64 帧异步协议回归。两张末帧截图均核对红、绿、蓝、白四色。GLES 包 SHA-256 为 `1fa3f2692313045629322fcdf63cfcbf04bc26c748526171e4c51463cf9ee137`，桌面 GL 包为 `ca1a27849acc51976462427b65f4af04ec30f26bb58bda33ce0b99ec9ae59c94`。

同一 worker 的 Venus 回归也通过两组 headless 交换链、两轮跨进程 DMA-BUF 导入以及 120 帧 KMS 呈现。条件渲染接入后的 GL 3.x 验收见下节。当前 GL/GLES 用例通过 GPU 读回，再把末帧写入 KMS framebuffer。

### Pad 上的桌面 OpenGL 3.1 条件渲染

Pad 的宿主 GLES 支持布尔遮挡查询。Virgl 在宿主缺少原生条件渲染入口时，用已结束的遮挡查询决定是否提交受条件控制的 GPU 操作。WAIT 在首次消费该查询时等待结果，NO_WAIT 在查询尚未完成时允许当前命令执行。两个 BY_REGION 模式使用全帧判定。条件绑定持有查询引用，直到解绑或副上下文销毁。 [Khronos 条件渲染规则](https://registry.khronos.org/OpenGL/extensions/NV/NV_conditional_render.txt) · [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-gles-conditional-render.patch)

guest 介质用 `tools/rootfs/virgl-probe/build-media.sh --gl-conditional` 生成。用例通过标准 EGL 请求桌面 OpenGL 3.0，原版 openEuler Mesa 24.0.3 返回 OpenGL 3.1，renderer 为 `virgl (Maleoon 920)`。像素检查覆盖四种模式中查询为零和非零时的 draw、clear、blit，另覆盖反向条件、复用查询后立即消费新结果，以及条件生效期间删除 guest 查询句柄。非零的计数来自既有布尔遮挡查询到计数的兼容实现，用例以零与非零判定结果。 [guest 用例](../tools/rootfs/virgl-probe/guest.c)

2026-11-23，在 SLG-W10 Pad（Maleoon 920、API 26）通过上述 28 次像素检查，以及原有 16 帧着色器和 64 帧异步协议回归。DRM/KMS 末帧的 HarmonyOS 窗口截图核对到红、绿、蓝、白四色。签名 HAP SHA-256 为 `4a078a63062627bed24f4e9a96a1d96c9a293316c1ed34bf83c88f1d1d720c4a`。同一 worker 复测 Mesa GLES 3.1 的 16 帧着色器、Venus 跨进程导入和 120 帧 KMS，均通过。请求 OpenGL 3.3 仍返回 `EGL_BAD_MATCH`。Compute dispatch 的条件路径、GLES 3.2、完整 API 一致性和窗口系统连续呈现仍待验收。

### GLES 3 的整数顶点输入

Android 的 HWUI 文字顶点把纹理坐标放在 `R16G16_UINT` 属性里，顶点着色器用 U2F 读取。GLES 3 和桌面 core profile 一样，纯整数顶点数组只能由整数类型的着色器输入读取；声明成 float 却按整数数组绑定，结果未定义。原 `use_integer()` 只认桌面 core profile 和厂商字符串为 `ARM` 的宿主，Maleoon 的厂商字符串不是 `ARM`，于是这台设备上的文字 UV 全部退化为零，所有字形都采样图集原点，Android 界面不显示文字。renderer 改为在 GLES 3.x 上也启用整数输入声明。 [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-gles-integer-vertex-inputs.patch)

2026-11-30，在 SLG-W10 Pad（MatePad 11.5 S，API 26）上复验。图形前缀按固定上游、Kernarium 链和上述补丁从零重建，worker 与 HAP 由该前缀构建；安装后不带任何启动参数运行 Ohdroid，Android 17 首次启动向导显示 “Welcome to Andarium” 和 “Start”，标题与按钮文字完整。签名 HAP SHA-256 为 `3fa3e2b6edf01bb809989850a1f90570c0920e32089156ee048c7603bb16be6f`。

### Virgl blob 的 scanout 与 flush

r28 的 gralloc（minigbm 的 virgl 后端）把显示缓冲分配为 HOST3D blob：Mesa 先通过 `SUBMIT_3D` 发带 `blob_id` 的 `PIPE_RESOURCE_CREATE`，内核再分配资源号发 `RESOURCE_CREATE_BLOB`，ioctl 返回的 `res_handle` 同时作为 3D 资源号。宿主上这类 blob 是 pipe resource，`virgl_renderer_resource_get_info` 能取到 `tex_id`。worker 原来把 blob 一律当 Venus 原生图像，`SET_SCANOUT_BLOB` 和对这些 blob 的 `RESOURCE_FLUSH` 都返回 `INVALID_RESOURCE`（0x1203），一次启动各 442 和 630 次。worker 按 Kernarium 的语义接受任意 blob 作 scanout：`SET_SCANOUT_BLOB` 校验后记为 virgl scanout，flush 命中当前 scanout 就像 3D 资源一样呈现，其余返回 `okNoData`，释放时清理。 [worker 实现](../runtime/virtio/gpu_virgl.cpp)

2026-11-30，同一台 Pad 复验。控制队列错误归零，hwcomposer 在两块 1280×704 blob 之间每帧 `SET_SCANOUT_BLOB` 翻页，向导画面正常。签名 HAP SHA-256 为 `953ae0f1f2b2e6f82e6de70fcf8aa5884ade3379f3f8018341ce3032c23211af`。

### Virgl 3D 帧缓冲的 KMS 呈现

ARM64 worker 用 renderer 的资源 ID 查找对应的 GL 纹理。宿主 EGL 窗口 context 和 Virgl 共享纹理，`RESOURCE_FLUSH` 在宿主 GPU 上将选定区域复制到 HarmonyOS NativeWindow。guest 沿用 DRM 的生产者 fence 等待机制。启用 `VIRTIO_GPU_F_UML_VIRGL_SCANOUT_FENCE` 后，3D 主平面沿用 Venus 的内核完成队列，等宿主读完源纹理才完成翻页。宿主使用 EGL native fence FD 异步回包。没有可导出的 FD 时，宿主等待本次 GPU 复制完成后回包。guest 原有 KMS dumb buffer 和 Venus blob 使用各自的呈现路径。 [EGL 呈现器](../runtime/display/virgl_scanout.cpp) · [内核补丁](../kernel/mainline-6.18/ohos-patches/drm-virtio-wait-for-UML-Virgl-texture-reads-before-flips.patch)

用本页 `gpu-2d` 内核和 Virgl worker 构建步骤，改用 `bash tools/rootfs/virgl-probe/build-media.sh --gbm-scanout "$busybox" "$work/deps/prefix/include/virgl" "$work/virgl-gbm-media"` 生成介质。原版 Mesa 用 EGL 在 GBM 窗口表面渲染，经 `gbm_surface_lock_front_buffer` 得到 GEM 帧缓冲。测试用 DRM page-flip event 控制缓冲区交还，并由宿主日志匹配 GEM 资源号、GPU 呈现和 fence 导出。末帧在窗口四个象限显示红、绿、蓝、白，以截图核对方向和颜色。 [guest 用例](../tools/rootfs/virgl-probe/gbm-scanout.c)

2026-11-23，SLG-W10 Pad（Maleoon 920、API 26）上完成 120 帧 640×480 XRGB8888 呈现和 119 次翻页事件。两个 Virgl 资源交替提交，120 次宿主 GPU 复制均提供有效完成 FD。末帧截图从左上到右下分别取到红、绿、蓝、白。签名 HAP SHA-256 为 `dcaa8356ac5c75c63ce1bfbe5f1ce4ba1ea5f5c8d059abf5b185c1d1c8ffe9c6`。相同内核与 worker 复跑 Venus 两组 headless 交换链、两次跨进程导入和 120 帧 KMS 翻页，以及 GL 3.1 经 dumb buffer 呈现。构建机 Virtio 回归和内核补丁重放通过，重放树为 `e46e88509c814120a455d284ca60a0260a6ce4d5`。

本次翻页用例使用 640×480 显示模式。Virgl 的显式生产者 fence、RGBA/RGBX 和活动窗口切换仍待验收。

用 `bash tools/rootfs/virgl-probe/build-media.sh --gbm-crop "$busybox" "$virgl_headers" "$work/virgl-crop"` 生成裁剪介质。GLES 向 768×576 的 GBM 缓冲绘制四色矩形，四周留黄色边。KMS 从源坐标 (48, 32) 扫描输出 640×480，后续翻页保留该裁剪区域。SLG-W10 Pad 完成 120 次带完成 FD 的宿主呈现和 119 次翻页。末帧四个象限共核对 36 个采样点，显示区域内无黄色边。测试复用当前 Ulix 内核和支持 Venus 的 worker。签名 HAP SHA-256 为 `46ab21da1a68f04a8ba833aca5dd0aab872c35c7811fee64193b4d35a1ac63df`。 [GBM 测试](../tools/rootfs/virgl-probe/gbm-scanout.c)

### Linux Virtio-GPU 驱动重新绑定

用 `bash tools/rootfs/virgl-probe/build-media.sh --gbm-rebind "$busybox" "$virgl_headers" "$work/virgl-rebind-media"` 生成介质。第一轮用 Mesa GLES 和 GBM 呈现 120 帧，结束客户端后，在 guest sysfs 解绑 `virtio_gpu`，确认 `/dev/dri/card0` 消失。绑定同一个 Virtio 设备后，重新打开 DRM 设备，建立独立的 GLES 上下文并重复相同负载。 [guest 测试](../tools/rootfs/gpu-probe/rebind.sh)

2026-11-23，SLG-W10 Pad 上，两轮分别完成 120 帧及 119 次翻页，宿主收到 240 次带源完成 FD 的呈现。App 与 UML 会话均未重启，DRM 控制队列无错误。用例覆盖 Linux 驱动解绑和重绑，沿用同一个 vhost-user 连接。签名 HAP SHA-256 为 `d22429e461ab37fb55269d9f058a7064f38dde685ed8e6a463fe9d03b5e45d81`。

### Virtio-GPU 传输重连

宿主 GPU 后端在上一个 vhost-user 连接断开后清理客体设备状态，并继续监听。下一个连接重新协商 Virtio 特性与队列，保留 App 的 Surface 绑定和帧通知序号。构建机测试在第一条连接关闭后检查旧资源 ID 已失效，第二条连接可以复用该 ID 创建新资源并呈现，帧通知序号从 2 接续到 3。 [宿主实现](../runtime/virtio/backend.cpp) · [构建机回归](../runtime/virtio/tests/transport_check.cpp)

用 `bash tools/rootfs/virgl-probe/build-media.sh --gbm-transport-rebind "$busybox" "$virgl_headers" "$work/virgl-transport-rebind-media"` 生成介质。按上节装配，使用新构建的 worker。若使用 Ulix 的网络内核构建诊断包，装配脚本需设置 `UML_OHOS_NETWORK_KERNEL=1`。此用例解绑的是 guest 的 `virtio-uml` 平台传输设备。首先确认 DRM 设备消失和宿主连接结束，再重新绑定、创建设备并呈现。

2026-11-23，SLG-W10 Pad 上，在同一 App 进程、UML 会话和 Surface 内通过。日志记录两次 DRM 初始化、一次宿主连接断开，以及前后各 120 次带源完成 FD 的呈现和 119 次翻页。重连后四个采样点依次为红、绿、蓝、白。无 DRM 控制队列或 Virgl 上下文错误。签名 HAP SHA-256 为 `dd84d7a1e1a51d7be16524664ed8b80622ee7d75c90c06408104958efdd1b6e9`。

Venus 复用同一重连流程。用 `bash tools/rootfs/venus-probe/build-media.sh --prime-rebind "$busybox" "$work/venus-rebind-media"` 生成介质，沿用上述内核和 worker。guest 重绑后通过 sysfs 找到同一平台设备的新 DRM 节点。Pad 实测从 `card0` 变为 `card1`。Mesa Venus 25.0.7 在重连前后各完成 120 帧、119 个有效 out-fence 和 60 次生产者等待检查。宿主同一 Surface 收到 240 次带源完成 FD 的呈现，复验末帧的四个采样点均为品红。DRM 控制队列无错误。宿主 OpenGLWrapper 在初始化和重连期间记录过 `EGL_BAD_CONTEXT`，本次两轮均完成呈现。签名 HAP SHA-256 为 `2d9e03fe6a20acc6f40dc64a046204017a964d6d6041caf6d1c118f3b0efefab`。

构建机用受控 FD 保持一笔真实 vhost-user 延后应答。重连并提交新请求后，旧信号不会完成新请求或写回旧队列。新信号只完成自身请求，fence ID 与新提交一致。这覆盖宿主传输和异步 fence 队列的清理。真机仍需验证物理 GPU 工作尚未完成时的重置。 [延后应答回归](../runtime/virtio/tests/transport_check.cpp)

### Virgl 显式生产者 fence

在 ARM64 构建机准备 Vulkan 开发头文件和 loader，先用 Venus 介质入口生成 `"$work/venus-explicit-media"`，再用 `bash tools/rootfs/virgl-probe/build-media.sh --gbm-explicit "$work/venus-explicit-media" "$busybox" "$virgl_headers" "$work/virgl-explicit-media"` 构建探针。沿用 `gpu-2d` 内核和同时启用 Virgl 与 Venus 的 worker。 [GBM 测试](../tools/rootfs/virgl-probe/gbm-scanout.c)

GLES 通过 GBM 绘制并导出本帧的 EGL native fence。探针用不绘图的 Venus timeline 提交生成一个可延迟完成的 fence，通过 `SYNC_IOC_MERGE` 合并两个生产者 fence，再交给 KMS 主平面的 `IN_FENCE_FD`。每笔非阻塞翻页先确认合并 fence 未完成且 KMS out-fence 等待至少 25 毫秒，再释放 timeline，等待 KMS 翻页完成并核对两个生产者。测试与 Venus 直接 KMS 用例共用同一套原子提交和 fence 检查。 [共用 KMS 测试逻辑](../tools/rootfs/gpu-probe/kms_scanout.c)

2026-11-23，SLG-W10 Pad 的 Virgl 用例完成 120 帧，119 次翻页全部等待生产者并收到有效 out-fence。宿主同样收到 120 次带源完成 FD 的呈现。Venus 对照用例完成 120 帧、119 个 out-fence、60 次等待检查，同批最多两个生产者 fence 在途。两次均无 DRM 控制队列或 Virgl 上下文错误。Virgl 和 Venus 签名 HAP SHA-256 分别为 `e67c59881ae371a199c52d557762e3ff152aa159689ea5081877bac277059c78` 和 `37a39bceec8000f7bed0b6cba808f33410ed90208777c6be12a8a6b4742ff249`。

### 原版 Weston 的 Wayland 呈现

`bash tools/rootfs/wayland-probe/build-media.sh "$busybox" "$work/weston-media"` 生成 ARM64 guest 介质。依赖锁定为 Debian trixie 的 Weston 14.0.2、Mesa 25.0.7 和 seatd 0.9.1，构建机无需安装这些运行时。沿用 `gpu-2d` 内核、Virgl/Venus worker 和签名测试 HAP。Weston 使用 DRM atomic modeset、GL renderer 和 kiosk shell。用例在没有虚拟终端和输入设备的诊断内核运行，用 seatd 管理 DRM 设备。 [介质入口](../tools/rootfs/wayland-probe/build-media.sh) · [Debian Weston 包](https://packages.debian.org/trixie/arm64/weston)

2026-11-23，SLG-W10 Pad 上的 Weston 报告 `OpenGL ES 3.1 Mesa 25.0.7-2+deb13u1` 和 `virgl (Maleoon 920)`。原版 `weston-simple-egl` 通过 Wayland 在 5 秒内绘制 152 帧。同期宿主日志记录 215 次 3D 帧缓冲呈现及完成 FD，两次平板截图均显示彩色三角形且位置不同。签名包 SHA-256 为 `75fd36ee27f4f23a87f480ef5a528061e3b4943b82f350bded8b2135c0bbc5fe`。

介质入口加 `--vulkan` 后，从标准 xdg-shell 和 `vkCreateWaylandSurfaceKHR` 创建 Weston 窗口及 FIFO 交换链，使用 Mesa Venus 提交 120 帧。初测中交换链正常提交，但 Weston 的 Virgl 上下文对 `PIPE_RESOURCE_SET_TYPE` 返回错误，最终截图为黑色。这一用例同时核对客户端提交、合成器导入、宿主扫描输出和实际像素。 [Vulkan WSI 验收用例](../tools/rootfs/venus-probe/headless.c) · [Wayland 窗口](../tools/rootfs/wayland-probe/window.c)

Weston 从 DMA-BUF 获得对应的 Virtio 资源，再经 `PIPE_RESOURCE_SET_TYPE` 把资源交给 GL。宿主按已注册的 NativeBuffer 校验格式、步长、偏移和尺寸，接受明确的线性 modifier 与由该 allocation 决定布局的隐式 modifier。OHOS 用同一块 NativeBuffer 创建 EGLImage，Virgl 纹理持有该引用直至释放。EGLImage 提供本机通道顺序。无命令数据的 fence 提交沿用正常的 Virtio 完成路径，供 Mesa 导出同步文件。 [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-egl-image.patch) · [OHOS 导入与校验](../runtime/virtio/gpu_virgl.cpp)

2026-11-23，同一平板上的 Venus 客户端完成 120 帧 640×480 BGRA8 Wayland FIFO 呈现。宿主将四个交换链图像逐一导入为 Weston 的 GL 纹理，Weston 的输出记录 121 次 Virgl 扫描输出及完成 FD，含启动帧。DRM 控制队列无错误。末帧截图四处采样均为 RGB `255,128,64`，与 Vulkan 写入的颜色一致。签名 HAP SHA-256 为 `c5195730bc3dc0b07475be81134e848839dc4b61b03947e33867b2bf924a9a0c`。用例逐帧等待 Vulkan 队列，交换链并行提交和多窗口同时合成仍待验收。

相同 worker 和内核通过 Weston GLES 复跑、Venus 两组 headless 交换链、两次跨进程 PRIME 导入及 120 帧 Venus KMS 翻页。renderer 补丁在钉选上游上重放成功，OHOS NDK 和构建机 Virtio 回归通过。

### Wayland 桌面 OpenGL 和 Vulkan 多帧提交

介质入口加 `--gl` 后，客户端通过 xdg-shell 创建窗口，向 Wayland EGL 请求桌面 OpenGL 3.0 context，用标准 EGL swap 提交 120 帧。2026-11-23，SLG-W10 Pad 上的原版 Mesa 25.0.7 返回 OpenGL 3.1 和 `virgl (Maleoon 920)`。Weston 仍使用 GLES 3.1 合成，宿主记录 121 次带完成 FD 的 KMS 输出，含启动帧。末帧截图四个象限的红、绿、蓝、白一致。签名 HAP SHA-256 为 `5ab19e41cde55fed25d831cf04536ad740fa6c77b05763ba00237db4d7f2ff81`。 [桌面 GL 用例](../tools/rootfs/wayland-probe/desktop-gl.c)

`--vulkan` 用例以三帧一批提交。每个渲染槽用自己的 fence 保护命令缓冲与 acquire semaphore，每张交换链图像独立持有 present wait semaphore。用例先提交全批命令，检查实际未完成的 fence 数，再依次呈现。 [Khronos 的交换链 semaphore 复用规则](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html) · [Vulkan 用例](../tools/rootfs/venus-probe/headless.c)

2026-11-23，SLG-W10 Pad 在六张 640×480 BGRA8 交换链图像上呈现 360 帧。实测最多三个提交 fence 同时未完成。Weston 的宿主输出记录 361 次 GPU 复制和完成 FD，含启动帧。DRM 控制队列无错误，末帧截图四点均为 RGB `255,128,64`。签名 HAP SHA-256 为 `b5f648c153f333f17941b9d83e40e01cceae53c994f3a31b4b5d91dfd6de41a0`。

复用更新后的 WSI 客户端构建独立的 Venus 介质，两组 headless 交换链各 16 帧、两次 PRIME 跨进程导入和 120 帧 KMS 翻页通过平板回归。

### Weston 桌面混合合成与图像长度

`bash tools/rootfs/wayland-probe/build-media.sh --mixed "$busybox" "$work/weston-mixed-media"` 在同一个原版 Weston 桌面会话中启动两个独立的 Wayland 客户端。OpenGL 窗口以 640×480 绘制四色区域，在第一帧交给 Weston 后启动 320×240 的 Vulkan 窗口。两个客户端的帧数和时间区间用于确认渲染并行，平板截图用于核对 Vulkan 前景和 OpenGL 背景同时可见。 [介质构建](../tools/rootfs/wayland-probe/build-media.sh) · [启动顺序](../tools/rootfs/wayland-probe/init)

320×240 BGRA8 NativeBuffer 的实际长度为 307,200 字节。旧 guest 内核按 16 KiB 对齐，把 311,296 字节作为 HOST3D blob 长度发给 Venus，宿主因此拒绝导出该分配。修复后，DRM GEM 依然按页计账，禁止 CPU 映射的 blob 将分配的实际字节数发给宿主。可映射 blob 的宿主共享窗口按 16 KiB 对齐。 [内核补丁](../kernel/mainline-6.18/ohos-patches/drm-virtio-preserve-byte-size-of-non-mappable-host-blobs.patch)

2026-11-23，SLG-W10 Pad 上六张 307,200 字节的 Vulkan 图像均通过 DRM PRIME 导入 Weston。OpenGL 3.1 完成 600 帧，Vulkan 在其中约 12 秒完成 360 帧，三个提交 fence 可同时在途。Weston 的宿主输出记录 605 次 GPU 复制与完成 FD。DRM 控制队列无错误，末帧截图同时核对到 Vulkan 窗口的 RGB `255,128,64` 和 OpenGL 窗口的四个底色。签名 HAP SHA-256 为 `6c5d91146ee9e53a6c62bed1bc7fabab61f480526fa7238ca0f8f7320a5cd756`。内核补丁重放树为 `b4e3335e2fa64ca8a5b877b52e4fcc387a9a8404`，OHOS NDK ELF 检查通过。

同一内核复跑 Venus 可映射内存的像素校验、两组 headless 交换链、PRIME 跨进程导入和 120 帧 KMS 页翻转。Virgl 的标准 GBM/KMS 用例也呈现 120 帧并收到 119 次翻页事件。

### 720p NativeWindow 呈现

帧通知按传输方式校验尺寸。CPU 帧的上界来自 640×480 像素共享区。NativeWindow 帧通知只携带尺寸和序号，GPU 资源及 HAP 接收端共用每边 4096 像素的上限。生产者在选择 Virgl 或 Venus 扫描输出时验证尺寸。 [帧通知契约](../runtime/display/frame_channel.hpp) · [HAP 接收端](../app/entry/src/main/cpp/display_probe.cpp)

介质入口加 `--mixed-720p`，Weston 选择 `Virtual-1` 的 1280×720 DRM 模式，600 帧的桌面 GL 窗口使用同一尺寸，360 帧的 Vulkan 窗口仍为 320×240。2026-11-23 在 SLG-W10 Pad 上通过。Weston 日志显示当前模式为 `1280x720@60.0`，HAP 收到 `native_frame size=1280x720`，宿主屏幕截图核对到两个应用的五种颜色，DRM 控制队列无错误。签名 HAP SHA-256 为 `67f8c5ad5012a8842779a12774f7814f2abe60148b51cfcc005c300a9e9a7db7`。

### Weston 720p 持续渲染

`bash tools/rootfs/wayland-probe/build-media.sh --mixed-soak "$busybox" "$work/weston-soak-media"` 生成持续渲染介质。沿用同一个 Weston DRM 桌面和混合用例的输出布局。OpenGL 3.1 客户端和 Venus Vulkan 客户端各呈现 18,000 帧，每 600 帧报告进度。Vulkan 以三帧一批提交，Weston 用 Virgl 的 GLES 合成，再通过 KMS 扫描输出到 HarmonyOS 窗口。

用同一 App PID 持续收集 `hilog -v epoch -P "$pid"`，从进度记录确认两客户端持续运行。用 `hidumper --mem "$pid"`、`hidumper -p "$pid" --fd -v` 和 `/proc/$pid/status` 采样内存及 FD。遇到常驻集增长时，用 `hidumper --mem-smaps "$pid" -v` 区分 UML guest RAM 映射与其他宿主映射，并核对 `hidumper --mem "$pid" --show-gpumem` 的 GPU 对象分类。

2026-11-23，SLG-W10 Pad 在同一 App PID、guest 会话和 Surface 中持续渲染约 10 分钟。两个客户端各完成 18,000 帧，600 帧进度报告的中位间隔为 20.02 秒，最大间隔为 20.19 秒。Vulkan 实测有三个同时在途的提交 fence。宿主收到 18,011 次带源完成 FD 的 Virgl 呈现，DRM 控制队列无错误。进行中与最终截图均核对了 OpenGL 的底色及颜色随帧变化的 Vulkan 窗口。

稳定阶段总 FD 和 DMA-BUF FD 分别为 131 和 18。宿主文件映射的 RSS 在启动后升至约 476 MiB，随后趋稳。最后约七分钟的总 RSS 约为 542～544 MiB，匿名 RSS 增加约 1 MiB。GL 和 Graph 分项在运行后段约为 38 MiB 和 13 MiB，结束渲染后 GL 一项回落至约 33 MiB。GPU 详细采样中，三个 context 的已用显存保持一致。签名 HAP SHA-256 为 `dfc6dc5e862f17ea90dcb588810d32dd85fc58686e9d139fb197f4f15fe507eb`。

### Virgl 静止帧恢复与后台呈现

扫描输出线程持有一张最后帧的 GPU 纹理。每次从 guest 资源复制到该纹理后，源读取的完成 fence 进入原有队列。显示通过第二次 GPU blit 将纹理送到 EGL 窗口。Surface 脱离期间，线程绑定同一 EGL context 的 pbuffer，继续接收和保存后续帧。新 Surface 到达时，以已保存的纹理重绘。销毁扫描输出时释放纹理和 EGL 资源。 [Virgl 呈现器](../runtime/display/virgl_scanout.cpp) · [EGL context 与 surface 绑定](https://registry.khronos.org/EGL/specs/eglspec.1.5.pdf)

用 `--mixed-720p` 介质，在两个客户端结束提交后，通过测试页的「移除 Surface」和「恢复 Surface」切换窗口。再返回主屏幕并重新打开同一个 Ability，应用进程和 guest 会话继续运行。2026-11-23，SLG-W10 Pad 两次恢复都记录了 `replay…size=1280x720`，其中 Surface 重建分配了新的 ID。恢复画面中央 1520×1170 区域逐像素一致。前台切换的截图在系统动画结束后取样。恢复期间 guest 没有新 KMS flush。

播放中复测在 GL 第 120 帧后切到后台。宿主记录 26 次未连窗的带 fence 复制，回到前台后先恢复保存的画面，再收到 436 次带 fence 的窗口呈现。OpenGL 和 Vulkan 分别完成 600 帧和 360 帧，DRM 控制队列无错误。签名 HAP SHA-256 为 `c30862a2b65fe2ec4d49f534d0ffb86b9a659129c914ce6a419a0afac2c91e0e`。GPU context 丢失仍待验收。

同一内核和 worker 通过 640×480 Virgl GBM 翻页、Venus 的两组 headless 交换链、PRIME 跨进程导入及直接 KMS 翻页，以及原有 2D 帧的回归。带 Venus 和独立 Virgl worker 的 OHOS NDK 构建、构建机 Virtio 回归均通过。

### 与 Ulix 内核配置联合构建

用 `build-disk-kernel.sh` 的 `ulix/kernel/desktop.tsv` 配置构建内核。NAT 和输入按 Ulix 的 worker 参数构建，再加入 Virgl、Venus 和 NativeBuffer 图像选项。两组参数可以链接到同一份 worker。GPU 构建的 A64 gadget 检查根据 renderer 精确检查宿主动态依赖。 [Ulix 构建参数](../ulix/README.md#构建) · [ELF 检查](../runtime/kernarium/check-a64-bank.py)

```bash
-DUML_OHOS_VIRTIO_VIRGL_PREFIX="$work/venus-deps/prefix" \
-DUML_OHOS_VIRTIO_VENUS=ON -DUML_OHOS_VENUS_NATIVE_BUFFER_IMAGE=ON
```

```bash
python3 -B runtime/kernarium/check-a64-bank.py "$work/source" "$ndk/llvm/bin/llvm-readobj" \
  "$work/worker/libuml_shell_worker.so" --network-worker --gpu-worker venus
```

2026-11-23，以 `ulix` 内核和上述 worker 装入 UMLMinimal 诊断 HAP，用 `--mixed-720p` 在 Pad 上复测。OpenGL 与 Vulkan 分别呈现 600 帧和 360 帧，原生窗口尺寸报告为 1280×720，最终截图通过五色检查，DRM 控制队列无错误。签名 HAP SHA-256 为 `28de7d88e0f9d3cf51f0e4ef667151be22ec46ea7c3dd678fc5bf9007bcc9262`。同一内核和 worker 用 `--prime-share` 通过两组 16 帧 headless 交换链、两次 PRIME 跨进程导入及 120 帧 KMS 翻页，收到 119 个 KMS out-fence。

### Ulix 桌面窗口接入

Ulix 与 UMLMinimal 共用帧接收器。CPU 路径沿用 24 字节帧通知和独立的共享缓冲区确认。原生帧通知携带 Surface 挂载序号，同一个 Surface ID 再次挂载时也能识别之前排队的通知。Ulix 页面退出或切到后台时断开 Surface，回到前台后接收宿主恢复的最后帧。装配脚本根据 worker 的 EGL 依赖设置应用的 `NEED_OPENGL`。 [帧接收器](../runtime/display/frame_receiver.hpp) · [Ulix 桌面接入](../runtime/frontend/desktop_session.cpp)

2026-11-23，在 SLG-W10 Pad 上通过 Ulix 的桌面选择、启动、控制台就绪与 XComponent 呈现路径运行 Weston 720p 混合验收介质。宿主记录 605 次带完成 FD 的 Virgl 呈现。按 Home 后回到同一个 App PID，宿主从缓存恢复静止画面，guest 未提交新帧。前后截图均核对到五种颜色，中心裁剪区 99.404% 像素完全一致，其余差异位于颜色边界四像素内。签名 HAP SHA-256 为 `d100727d0fcf0825cc25d1b2d6a4c26cfb6f51d9470d349711cb138c45be83e5`。该介质的桌面会话由 Weston 验收程序启动，常规 Xfce 启动脚本仍采用随镜像附带的 Xorg 配置。

复验用 `UML_WAYLAND_START_HOOK=ulix/tests/wayland-start-hook.sh bash tools/rootfs/wayland-probe/build-media.sh --mixed-720p "$busybox" "$work/ulix-graphics-media"` 生成验收 initramfs，装配时作为 Ubuntu initramfs 传入，Pad 上从 Ulix 选择 Ubuntu Xfce 启动。 [验收介质入口](../tools/rootfs/wayland-probe/build-media.sh)

同一 worker 与常规双发行版介质装配后，Pad 上的 Alpine Xfce 通过 640×480 共享缓冲区呈现。切到后台并回到同一 App PID 后，桌面壁纸采样区域逐像素一致。签名 HAP SHA-256 为 `b24c7395fc15d55a6dd4dae62ca97df73162f503b727edc2c0e98013daa6eeaa`。

同一签名包在 Alpine 3.24.4 上安装 `mesa-dri-gallium`、`mesa-vulkan-virtio`、`mesa-utils` 和 `vulkan-tools` 后试验 Xorg glamor。将 `20-ulix-gpu.conf` 改为 `AccelMethod "glamor"` 和 `ShadowFB "false"`，Xorg 日志显示 `Refusing to try glamor on llvmpipe`，`glxinfo -B` 也报告 llvmpipe。宿主 renderer 已初始化，Xfce 实际通过 CPU 共享缓冲区输出。Alpine 3.24 的 Mesa `26.1.6-r0` 构建配方在 aarch64 上启用 Venus，Gallium 驱动列表缺少 `virgl`。Alpine 上游恢复 Virgl 的提交可以直接应用到这份配方，以同版本 Mesa 创建发行版内的对照包。 [Alpine 3.24 Mesa 构建配方](https://github.com/alpinelinux/aports/blob/b94e73658216f4e91c701bfdeb420e6874910a74/main/mesa/APKBUILD) · [上游 Virgl 配方变更](https://github.com/alpinelinux/aports/commit/1251eda83ab0d72db37a1e5c9745a36cefe5027a)

`mesa-vulkan-virtio` 提供 Venus ICD。用 `vulkaninfo` 或 `vkcube` 复验时还需显式安装 `vulkan-loader`。Pad 上从常规 Alpine Xfce 会话执行 `vulkaninfo --summary`，Mesa 26.1.6 枚举出 `Virtio-GPU Venus (Maleoon 920)`，设备 API 版本为 Vulkan 1.3.309。运行 `vkcube --wsi xcb` 时，Mesa 报告缺少 DRI3，客户端随后崩溃。设备枚举已通过，X11 窗口呈现待开启 Virgl/glamor 后复验。 [Alpine Vulkan loader](https://pkgs.alpinelinux.org/package/v3.24/main/aarch64/vulkan-loader)

Pad 上复现了强制结束 Ulix 后残留 `/tmp/.X0-lock` 阻塞下一次 Xorg 启动。Alpine 引导现在将 `/tmp` 挂为 `1777` 的 tmpfs。在保留测试盘的情况下更新引导脚本后，冷启动检查了挂载选项，并确认上次启动的锁文件和临时标记均不可见。新构建的 Alpine 种子盘也通过了分区与 ext4 检查。（该 Alpine 引导脚本与 Alpine 磁盘构建已随 Ulix 移除，本节为历史验收记录。）

用 Alpine 3.24 aarch64 环境构建对照包。在独立 aports worktree 中对 `b94e73658216f4e91c701bfdeb420e6874910a74` 应用上游 `1251eda83ab0d72db37a1e5c9745a36cefe5027a` 对 `main/mesa/APKBUILD` 的变更，再从该目录运行 `abuild -r`。该变更生成 Mesa 26.1.6-r1，启用 Virgl。在测试盘内用同一次 `apk add` 安装构建产出的 `mesa`、`mesa-dri-gallium`、`mesa-egl`、`mesa-gl`、`mesa-gles`、`mesa-gbm` 和 `mesa-vulkan-virtio`，将 Xorg 配置设为 glamor 并关闭 ShadowFB。

Pad 上的常规 Xfce 用这组包运行 `glxgears` 和 `es2gears_x11`，两个窗口均呈现了旋转齿轮。guest 枚举的 OpenGL 和 OpenGL ES 渲染器为 `virgl (Maleoon 920)`，宿主日志记录 2,506 次带源完成 FD 的 Virgl 呈现。按 Home 再启动同一 App PID，宿主重挂 Surface 并重绘缓存帧。签名 HAP SHA-256 为 `a1e87b6d8d8d4899127764bff8382c715329f61529da3ae46abac4594e986478`。`vkcube --wsi xcb` 已能选择 Venus 设备，随后的客户端崩溃使 X11 Vulkan 窗口尚未通过验收。

在同一 Xfce 会话单独运行 `vkcube --wsi xcb`，用 GDB 读取调用结果。`vkCreateSwapchainKHR` 返回 `VK_ERROR_OUT_OF_DEVICE_MEMORY`，交换链句柄保持空值。发行版的 `vkcube` 随后进入 `vkGetSwapchainImagesKHR` 并崩溃。默认配置与 `VN_PERF=no_tiled_wsi_image` 均复现客户端崩溃。下一步定位 Vulkan X11 交换链分配返回该错误的具体环节。 [Vulkan-Tools 1.4.347 调用点](https://github.com/KhronosGroup/Vulkan-Tools/blob/v1.4.347/cube/cube.c#L1532-L1543)

进一步跟踪 Mesa 26.1.6-r1，X11 的 DRI3 同设备检查返回 false，走 PRIME 缓冲区复制。Venus 为 500×500 BGRA8 交换链请求 1,024,000 字节的可映射、可共享 HOST3D blob，创建 ioctl 未取得 GEM 句柄。仅在调试进程内改变同设备判定后，Mesa 仍使用 PRIME 缓冲区复制，改为请求可共享 blob，创建也失败。两个用例各有一次独立的 4,096 字节可共享 blob 请求失败。关闭 Venus 的异步图像和内存分配后，图像创建成功，失败点仍在 HOST3D blob 创建。宿主记录创建失败的 context、flags、size 和协议应答，供核对 guest 请求。

宿主 Vulkan 为默认 PRIME 缓冲区导出 FD 时，`vkGetMemoryFdKHR` 返回 `VK_ERROR_OUT_OF_DEVICE_MEMORY`。在调试进程内选用原生图像后，NativeBuffer 分配和共享成功，随后宿主在查询线性图像布局时崩溃。renderer 现在用 NativeBuffer 实际分配的行距和图像高度回答线性图像的 `COLOR` 布局查询，并保留显式 modifier 图像的 `MEMORY_PLANE_0` 查询。在 Pad 上通过该诊断路径运行 `vkcube --wsi xcb`，Xfce 成功导入三张 500×500 BGRA 图像，行距均为 2048 字节，两次截图确认窗口内的立方体继续旋转。签名 HAP SHA-256 为 `3e07844a743cb8e37f0383ad5709d53596135d6a6a85e9eda2247ed3069ce1ad`。

补丁在 DRI3 打开的设备 FD 和 Vulkan 报告的 DRM 设备间核对主设备号与次设备号，识别同一个平台 Virtio-GPU。X11 服务器未提供显式 modifier 时，只有 DRI3 已取得同一设备、Venus 确认可导出所请求的线性图像、尺寸与层数满足限制，才使用这个原生图像路径。保留跨设备 PRIME 复制和已有显式 modifier 路径。 [Mesa 26.1.6 补丁](../graphics/guest/venus/mesa-26.1.6/x11-linear.patch)

用 Mesa 26.1.6 源码复验，归档 `mesa-26.1.6.tar.xz` 的 SHA-256 是 `5296b88a0f1e012e2cb9ada150a2bbadf728ca81e5a4fb2ab43c83a4d2158606`。在 Alpine 3.24 aarch64 的 Mesa 构建环境中应用上述补丁，保留本节前述提供 Virgl 的 Alpine 软件包。单独构建 Venus ICD 的命令如下。

```sh
patch -p1 < "$repo/graphics/guest/venus/mesa-26.1.6/x11-linear.patch"
meson setup build --buildtype=release -Dplatforms=x11,wayland \
  -Dgallium-drivers= -Dvulkan-drivers=virtio -Dvulkan-layers= \
  -Dllvm=disabled -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dvideo-codecs=
meson compile -C build vulkan_virtio
```

在 Ulix 的 Alpine 测试盘中保留原 ICD 副本，将 `build/src/virtio/vulkan/libvulkan_virtio.so` 放到发行版 ICD 清单所指的 `/usr/lib/libvulkan_virtio.so`。从 Xfce 启动 `vkcube --wsi xcb --width 500 --height 500 --c 1500` 和 `vkcube --wsi xlib --width 320 --height 240 --c 600`，通过系统 Vulkan loader 选择驱动。这份补丁供对照测试原生图像路径，并保留在研发分支上供复现。

SLG-W10 Pad 上，两条命令均选择 `Virtio-GPU Venus (Maleoon 920)` 并正常退出。宿主成功导入各三张原生图像，两组行距分别为 2048 和 1280 字节，记录 2093 次带完成 FD 的呈现。xcb 运行期间两次截图确认立方体角度变化。测试使用常规 Xfce 会话和系统 Vulkan loader。签名 HAP SHA-256 为 `39a8f51143a969dd5f68e9177ae614f0eb006717747eb18655b16fd31daf5007`，测试 ICD SHA-256 为 `96cf49171a076b47ba1a550c4daddce3736114c5ac39634cce754b56c097cae1`。

### Ulix 全新安装的 GPU 桌面

常规装配使用同时启用 Virgl 和 Venus 的 worker。桌面启动器读取 guest 已协商的 Virtio-GPU 特性，按发行版安装 Mesa 包并选择 Xorg glamor 配置。没有 Virgl 时仍使用原有的软件绘图配置。Alpine 3.24 使用附带的签名 Mesa 仓库。Mesa 26.1.6-r1 沿用上游启用 Virgl 的配方，不修改 Mesa 源码。桌面和其它依赖仍按需安装。 [Ulix 构建入口](../ulix/README.md#构建)

在全新安装的 Pad 上，首次接入发现 Virgl 3D 的 512 个资源上限让 Xfce 持续收到 `RESOURCE_CREATE_3D` 的 `ERR_OUT_OF_MEMORY`。去除固定上限后沿用 renderer 和实际内存分配的错误返回。重新清除 Ulix 测试数据并安装，资源数达到旧上限后继续呈现，后来可见 Xfce 面板和壁纸。Xorg 日志报告在 `virgl (Maleoon 920)` 上启用 glamor 并初始化 DRI3，`glxinfo` 报告同一 renderer。原版 Mesa Venus 枚举到 `Virtio-GPU Venus (Maleoon 920)`，`vkcube --wsi xcb --c 1200` 正常退出。GLES 齿轮用例报告约 39～42 FPS，按预设超时结束。应用层完成记录和宿主呈现日志已有，截图中的桌面停留在缓存画面，窗口持续出图仍需复验。签名 HAP SHA-256 为 `6515069054d96b62e77c269846e0857ebc3eae7aa0657fb20a1f35686fe3ceb6`。 [Virgl 资源分配](../runtime/virtio/gpu_virgl.cpp)

首次安装的 GPU 桌面日志曾出现 `SUBMIT_3D` 的 `ERR_UNSPEC`。还需把错误对应到 Virgl/Venus context、命令提交或 fence 应答。Alpine 构建机安装测试通过，覆盖断网失败、签名依赖安装和重新断网验证安装状态。Ubuntu 已构建出带 GPU 安装策略的种子盘。此轮的真机验收使用 Alpine。签名 HAP 为 83,986,808 字节，本地仓库使 Alpine 压缩种子盘增加约 13 MB。

保留上述 Alpine 磁盘并重启 Ulix，沿用同一内核、Mesa 软件包和默认 Xfce 入口。延时启动 GLES 齿轮和 Vulkan 立方体，让每个用例都在桌面可见时开始。三张 GLES 截图和两张 Vulkan 截图核对到窗口内部画面变化，宿主分段记录 911 和 1,480 次带源完成 FD 的呈现。Vulkan 完成 1,000 帧并正常退出。guest `dmesg` 的 DRM 控制队列错误计数为 0，宿主命令拒绝、fence 创建失败和超时诊断均未触发。对照 HAP SHA-256 为 `8ea2ab1d4e5b17ca97ea2d79ef2efcf64efff1efdf0f935f8e621bb28efdd586`。

在同一诊断包上清除 Pad 的 Ulix 测试数据，再从常规入口安装并启动 Alpine Xfce。安装完成后运行原尺寸的 `vkcube --wsi xcb --c 1500`，应用在切回桌面前已经开始运行。连续三张截图核对到立方体变化，应用正常退出，guest DRM 控制队列报错计数为 0，宿主未出现命令提交或 fence 诊断。此前的 `SUBMIT_3D` 错误此次未复现。

同一全新安装后的会话并行运行 `glxgears`、`es2gears_x11` 和 `vkcube --wsi xcb --width 265 --height 250 --c 900`。三张相隔约 5 秒的截图同时显示三个窗口，各窗口独立采样区域都有像素变化。Vulkan 完成 900 帧，两个齿轮程序按预设超时结束。本段记录 1,326 次带源完成 FD 的宿主呈现，guest DRM 控制队列错误计数为 0。

### Ulix Xfce 运行中切换分辨率

沿用上述签名 HAP 和 Alpine Mesa 软件包，在 SLG-W10 Pad 上从常规入口启动 Xfce。GLX 报告 `virgl (Maleoon 920)`。从该会话同时运行 `glxgears -info`、`es2gears_x11 -info` 和 `vkcube --wsi xcb --width 235 --height 180 --c 4000`。用 `xset s off -dpms` 暂停测试期间的 X11 空闲消隐。渲染中执行 `xrandr --output Virtual-1 --mode 1280x720`，等三个窗口稳定出图后用同一命令恢复 `640x480`。

HarmonyOS 在同一 Ulix 进程收到两次新尺寸通知，Virgl 扫描输出依次切换到 1280×720 和 640×480。宿主日志中，最后一个旧尺寸成功呈现与第一个新尺寸成功呈现分别间隔 209 和 172 毫秒，两边的帧均有源完成 FD。每段各取两张截图，在三个窗口内容区独立确认像素变化，覆盖切换前、1280×720 及切回后的出图。

三段均保留原 Xorg 和渲染进程。Vulkan 选择 `Virtio-GPU Venus (Maleoon 920)`，完成 4,000 帧并正常退出。两个齿轮程序在最后一段仍约 22 FPS，随后由测试脚本结束。Guest DRM 控制队列的错误计数在测试前后均为 0。

### 原版 Mesa 的 X11 PRIME 路径

正式目标是让 guest 使用发行版的 Mesa 驱动，通过标准 Virtio-GPU、DRM PRIME 和窗口系统接口呈现。未改动的 Mesa Venus 已通过 Weston Wayland 窗口和直接 KMS 测试。其 X11 路径还有一项不同的要求。Mesa 用 `vkCmdCopyImageToBuffer` 把图像写入线性 `VkBuffer`，再通过 guest DMA-BUF 交给 Xorg。因此，宿主既要提供可共享的缓冲区，还要用 Xorg 提交的尺寸、行距及像素格式将同一份数据交给 GL 合成器，并保证每一帧的生产与复用顺序。

当前 renderer 已通过 OHOS 外部内存接口为普通 host-visible 内存导出 NativeBuffer。显式请求 DMA-BUF 的 `VkBuffer` 在原路径会交给宿主 Vulkan 的 FD 导出接口，Pad 上已实测失败。Pad 的 EGL 另行报告缺少 `EGL_EXT_image_dma_buf_import`。补齐宿主侧路径需分别验证显式导出、Xorg 可消费的线性图像视图，以及合成完成前的缓冲区复用同步。 [Mesa 26.1.6 PRIME 实现](https://gitlab.freedesktop.org/mesa/mesa/-/blob/ffa422e53d59a4938b38abd5c3fc319555da31dd/src/vulkan/wsi/wsi_common_drm.c) · [渲染器的内存转换](../runtime/display/virgl-deps/virglrenderer-in-process-native-memory.patch)

复验此处的早期故障时，使用 `3988021` 的 renderer 构建说明，在 `build-virgl-deps.sh --venus` 生成的源码上追加下列探针并重建。用相同内核装配 Ulix，在 Alpine 恢复未修改的 Mesa Venus 26.1.6 ICD，再从 Xfce 运行 `vkcube --wsi xcb`。 [PRIME 缓冲区诊断补丁](../runtime/display/tests/host-gpu/virglrenderer-native-prime-buffer-probe.patch)

Pad 上使用未修改的 ICD，SHA-256 为 `f59c2b3b58128f2f5e675737c1cdd489085dc10320f204be16970222f12f0543`。宿主转用 OHOS 外部内存后，成功导出一个 4096 字节的可共享缓冲区以及三个 1,032,192 字节的可映射、可共享交换链缓冲区。Xorg 随后以 500×500，行距 2048 字节请求三张图像，Virgl 在 `PIPE_RESOURCE_SET_TYPE` 返回 `EINVAL`。失败已推进到宿主的缓冲区到纹理转换。下一步验证原生缓冲区能否提供可采样的同布局 GPU 视图，或通过带完成 fence 的 GPU 复制交给 Virgl。签名诊断 HAP SHA-256 为 `f90fb7f292608ce0162f99d388622ad0ebf0eaa35ed541ac330cc5b74ded83cd`。

同一 Pad 的 GLES 报告 `GL_EXT_external_buffer`。用 `--ps umlVulkanMemoryCheck true` 启动宿主探针，两组输入分别来自 Vulkan 内存导出和 `OH_NativeBuffer_Alloc` 的 BLOB 分配，数据布局均为 500×500，每行 2048 字节。Vulkan 导出大小为 1,032,192 字节，报告的 NativeBuffer 几何为 1,032,192×1。分配器创建的 BLOB 可作 Vulkan `VkBuffer` 导入，支持的内存类型为 `0x2`。两种 BLOB 调用 `glBufferStorageExternalEXT` 均在驱动导入 FD 时失败，GL 返回 `0x505`，像素校验均为 0 帧。16 KiB 原生内存与 Vulkan 读写回归通过。签名诊断 HAP SHA-256 为 `889454f45ab179ea0b02321f091c7116fc9d46cf44737dbb69e966a9b1a66c25`。 [宿主探针](../runtime/display/tests/host-gpu/vulkan_native_buffer_check.c) · [GL_EXT_external_buffer](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_external_buffer.txt)

两种 BLOB 都通过了宿主 GPU 复制回归。Vulkan 每帧写入不同的像素，用 `vkCmdCopyBufferToImage` 按 2048 字节源行距复制到 500×500 BGRA NativeBuffer 图像，并导出完成 SYNC_FD。GLES 通过 EGLImage 使用图像，在 GPU 队列中等待该 FD，每帧核对首尾对角像素。两组各通过 16 帧，各收到 16 个有效 FD。每次复用由探针的 GLES 读回确认上一帧读取完成。独立创建的第二个 Vulkan 逻辑设备也能导入第一个逻辑设备导出的 1,032,192 字节 BLOB，前 16 KiB 的 GPU 读写和别名校验通过。签名诊断 HAP SHA-256 为 `6630b0600b65005e7f21ec1801ebd5e566b12d1afb7589f59e88d959edcc044a`。接入 Virgl 时需要在使用原版 Mesa 的 X11 会话中验证从 guest 渲染 fence 到复制提交，再到合成和复用的顺序。 [GPU 复制和同步探针](../runtime/display/tests/host-gpu/vulkan_native_buffer_check.c)

GPU 复制已抽入 UML 的 Vulkan 运行时。它检查原始缓冲区的尺寸、行距、偏移和可访问长度，复用扫描输出的 Vulkan 设备和原生图像导入，分别接收生产完成和前一轮合成读取的 SYNC_FD。完成 FD 交给下一次 GLES 读取。探针给 `UML_OHOS_HOST_GPU_CHECK=ON` 的 UMLMinimal 加 `-DUML_OHOS_HOST_GPU_KERNARIUM=/path/to/prepared/kernarium`，以 `--ps umlVulkanMemoryCheck true` 启动，使用两个独立 Vulkan 逻辑设备。Pad 上两种缓冲区来源各核对 16 帧，各处理 16 个生产 FD、15 个复用读取 FD，并导出 16 个复制完成 FD。该用例在验证时执行 GLES 读回，真实桌面中的并发生产、采样和释放仍待联合测试。签名 HAP SHA-256 为 `8b773c6db4a06b4db46d9c2484cd1558af268489d954c040946d625db4904a25`。 [Vulkan 运行时](../runtime/display/vulkan_blob_scanout.cpp)

Virgl 从 Venus 导出的可共享线性缓冲区建立原生图像视图，在采样或复制源纹理前刷新。UML guest 在协商 PRIME 同步特性后，提交合成命令前等待该 dma-buf 中其它时间线的生产 fence。宿主将前一次 GLES 读取的完成 FD 导入 Vulkan，再让 GLES 等待新的复制完成 FD。首次接入在同一个 EGL 读取上下文中验收。原有直接导入 NativeBuffer 图像仍沿用原始布局。 [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-prime-buffer.patch) · [内核补丁](../kernel/mainline-6.18/ohos-patches/drm-virtio-wait-for-shared-GPU-blob-producers-before-Virgl.patch)

在 Pad 的 Ulix Alpine Xfce 会话中用原版 Mesa Venus 26.1.6 ICD 复验，两条 `vkcube` 命令正常退出。XCB 呈现 1500 帧，窗口为 500×500，交换链行距 2048 字节。Xlib 呈现 600 帧，窗口为 320×240，行距 1536 字节。两组各有三张图像通过宿主复制接入 EGL。运行中多张截图核对到旋转立方体，宿主记录 2135 次带完成 FD 的 Virgl 呈现。签名 HAP SHA-256 为 `35c7edd3e93b87e2fc272275b8106962e8b0fb7a4cc2e701d72eb92ce3c74e22`，内核重放树为 `98ee1e24d81682d17d608e3558ac4680b67441f0`。

同一签名包重新启动 Xfce，并行运行 `glxgears -info -geometry 200x150+20+38`、`es2gears_x11 -info` 和 `vkcube --wsi xcb --width 300 --height 280 --c 900`。截图确认三个窗口同时出图。两个齿轮进程在预设的 65 秒后结束，Vulkan 进程完成 900 帧并返回 0。GLX 枚举到 `virgl (Maleoon 920)`，Vulkan 枚举到 `Virtio-GPU Venus (Maleoon 920)`。guest 的 Virtio-GPU sysfs 特性位 26 已协商，原版 Venus ICD 哈希与前次一致。宿主记录 1469 次带完成 FD 的 Virgl 呈现，日志中没有 DRM 控制队列错误或 Virgl 上下文错误。

同一签名包把两个齿轮用例的 `timeout` 扩到 720 秒，Vulkan 改为 `timeout 720 vkcube --wsi xcb --width 300 --height 280 --c 12000`。同一 App 进程内，Vulkan 完成 12,000 帧并正常退出，第一笔 PRIME 复制到末次带 fence 呈现间隔约 9 分 41 秒。两个齿轮进程均按预设超时结束，末段各约 1 FPS。第 1 和第 6 分钟截图核对到三个窗口同时出图。宿主共记录 12,392 次带源完成 FD 的 Virgl 呈现，日志无 DRM 控制队列和 Virgl 上下文错误。第 4 至第 9 分钟总 FD 稳定为 317，Vulkan 退出后回落至 236。混合负载第 1 至第 9 分钟 RSS 约 739～748 MiB。此轮验证连续出图、进程持续运行和 FD 回落，X11 的窗口刷新速率需要单独测量。

### X11 空闲消隐与帧率

上述长测从首帧到停止宿主呈现共 599.976 秒。平板上的 Xorg 会话配置为空闲 600 秒后消隐。把 X11 空闲阈值临时缩到 6 秒，保持同一 `glxgears` 进程和场景，消隐时测到 1.001 FPS，唤醒后连续三次采样为 29.575～29.779 FPS。消隐期间无宿主呈现，客体 DRM 拒绝新的 vblank 请求。唤醒前后的可见阶段各记录 60 个 DRM CRTC sequence 事件，相邻间隔为 16.684 毫秒，无目标序号遗漏。独立运行中，Vulkan 退出后的 GLX 两次采样为 29.042 和 29.171 FPS。Xorg 在屏幕消隐且没有可用 CRTC 时使用 1 Hz Present 定时。 [Xorg 21.1.21 源码发布包](https://www.x.org/releases/individual/xserver/xorg-server-21.1.21.tar.xz)

可在同一 X11 会话中用 `xset q` 查询屏保和 DPMS，运行 `glxgears` 后执行 `xset s 6` 并等待消隐，再用 `xset s off` 和 `xset s reset` 对照唤醒后的速率。实际测试通过 Xlib 的 `XGetScreenSaver`、`XSetScreenSaver` 和 `XForceScreenSaver` 完成，并恢复实测的 600 秒阈值。双上下文修复版 worker 用于对照，两份诊断 HAP SHA-256 分别为 `e57d8365e1a78158cb0a46e84c943a0b35c8f30911177cecd084213d62956c7b` 和 `be874a8b6b16cb936c2e794143d79281a2b5389f9d3b45978cdad9f459c793b9`。

一次 15,000 帧复跑在启动时把核心屏保设为 0，约 10 分 16 秒后停止宿主呈现，Vulkan 因 780 秒超时退出。独立对照确认 DPMS 默认启用，待机、挂起和关闭阈值各为 600 秒。保持核心屏保为 0，只把 DPMS 的 Off 阈值改为 6 秒，进入 Off 后宿主停止呈现。禁用 DPMS 后画面继续更新，后段 GLX 恢复至 29.773 FPS。测试退出时恢复两组初始值。签名 HAP SHA-256 为 `df0275707574a124010641c9f761682644041b4806de410df8aa8b0195063c1e`。

持续渲染测试在当前 X11 会话中执行 `xset s off -dpms`，用 `xset q` 确认 Timeout 为 0 且 DPMS Disabled。结束后恢复测试前读取的设置。只关闭核心屏保时，DPMS 仍独立计时。 [xset 手册](https://www.x.org/archive/X11R7.5/doc/man/man1/xset.1.html)

`xset s 600` 设置核心屏保的输入空闲超时。`xset dpms 600 600 600` 设置 DPMS 的 Standby、Suspend 和 Off 三个输入空闲阈值。两组参数都以秒为单位。恢复初始设置时也需恢复 DPMS 的启用状态，可用 `xset +dpms`。

2026-11-23 在同一台 Pad 上临时关闭这两组计时，沿用上述签名 HAP 和原版 Mesa 26.1.6 ICD。并行运行 `glxgears`、`es2gears_x11` 和 `vkcube --wsi xcb --width 300 --height 280 --c 15000`。Vulkan 正常退出，两个齿轮进程按预设超时结束。末段 GLX 为 26.681～27.682 FPS，GLES 为 21.774～21.783 FPS。宿主同一进程内记录 800.161 秒、17,644 次带源完成 FD 的呈现，其中 4,845 次在 600 秒以后。超过 11 分钟时的两张截图确认三个窗口仍在更新。第 4 至第 11 分钟 FD 为 317～320，Vulkan 退出后降至 242。DRM 控制队列和 Virgl 上下文均无错误。

### 同一 PRIME 缓冲区由多个 Virgl 上下文读取

Virgl 在实际消费纹理的 EGL 上下文中执行复制等待，并在提交 draw、compute sampler、资源复制或 blit 后导出读取完成的 SYNC_FD。FD 由该原生纹理持有，下一次 Vulkan 复制消费它。shader blit 在内部 blitter 上下文切换完成后才等待复制，读取结束后也在该上下文导出 fence。直接共享的原生图像仍走原有路径。 [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-reader-fences.patch)

EGLImage 通过 `glEGLImageTargetTexture2DOES` 导入时使用单层可变纹理。Virgl 原先根据格式是否支持不可变存储决定是否限制 mipmap 层级，忽略了导入时回退到可变存储的情况。改为检查纹理实际的存储标志后，复制用的纹理层级设置为 0 至 0。 [OpenGL ES 3.2 规范 §16.2](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf)

`bash tools/rootfs/venus-probe/build-media.sh --prime-readers "$virgl_src" "$busybox" "$work/prime-readers"` 生成回归介质。使用同一内核分别用各版本 worker 签包，按 Venus 诊断包方式以 `umlShell gpu-2d` 启动。Guest 用 Venus Vulkan 导出 RGBA8 线性缓冲区，通过两个独立的 DRM 文件各建一个 Virgl 上下文，确认两者导入同一宿主资源。每轮 Vulkan 写入不同颜色，两个上下文各提交一笔复制，再收集双方 fence 和完整像素读回。 [guest 回归](../tools/rootfs/venus-probe/prime-readers.c)

2026-11-23，SLG-W10 Pad 上，原版 worker 拒绝第二个读取上下文。仅加入 fence 交接后，两个上下文都提交成功，直接纹理复制仍返回 `GL_INVALID_OPERATION`。加上可变纹理层级设置后，同一个 64×64 资源在两个上下文之间交替复制 64 轮，共通过 128 次逐像素验证。复测使用原版 Debian Mesa Venus 25.0.7。签名 HAP SHA-256 为 `fcc9dc0adadbbe42c7212dd7b20c0f9f9fea29a3d591e10e1dd77819034a2dab`，固定上游版本的 renderer 补丁重放、NDK 构建、A64 worker 和构建机 Virtio 回归均通过。

同一 worker 在 Ulix Alpine Xfce 重跑 65 秒混合用例。三个窗口同时出图，原版 Mesa 26.1.6 ICD 的 Vulkan XCB 用例完成 900 帧并返回 0。两个齿轮用例按预设超时结束。宿主记录 1,499 次带源完成 FD 的呈现，无 DRM 控制队列或 Virgl 上下文错误。签名 HAP SHA-256 为 `1a0c848291aedf39c26f937865cc1008e8ebf0cf27810ced403d5100115651c0`。

## NativeBuffer FD 与宿主 Vulkan 的共享验证

用 API 26 的 UMLMinimal 调试包开启 `UML_OHOS_HOST_GPU_CHECK`，以 `--ps umlVulkanMemoryCheck true` 首次启动 Ability。Image 介质和 UML 内核在这个单项测试中不参与。探针分配 64×64 RGBA8888、可供 CPU 和 GPU 访问的 `OH_NativeBuffer`，取得 `BufferHandle.fd` 后映射全长。在宿主进程先比对 FD 映射与 `OH_NativeBuffer_Map` 的别名，再导入 Vulkan 并绑定为 `VkBuffer`。GPU 将 CPU 写入复制到单独的读回缓冲，随后改写导入缓冲。GPU 完成 fence 后核对两个映射的全部 16 KiB。 [HarmonyOS 外部内存接口](https://developer.huawei.com/consumer/en/doc/harmonyos-references/vulkan-oh-external-memory-guidelines/)

2026-11-23 在 2in1 设备的 Maleoon 935 执行。FD 的宿主 `mmap(MAP_SHARED)`、CPU 别名、Vulkan 导入和双向数据校验通过。NativeBuffer 分配大小 16384、步长 256、宿主页 4096。FD 的 `fstat` 返回字符设备模式 `020000` 和 `st_size=0`。现有的 vhost-user action 校验、UML 共享窗口和普通 RAM 映射均按文件描述符的 stat 大小校验，普通 RAM 路径还要求常规文件。为 GPU FD 提供映射时，边界必须来自仍被引用的 NativeBuffer 分配，且跟普通 RAM FD 的校验分别维护。

### ARM64 guest 与 Vulkan 直接共享

第一轮证明 guest、宿主 CPU 和 Vulkan 能直接使用同一个 NativeBuffer。现在 `NativeGpuBuffer` 持有分配或导入的 OHOS 引用，用 `BufferHandle.size` 校验共享长度，并将实际 FD 和范围交给 `GpuBufferBacking`。一个设备可同时发布多个缓冲区。vhost 和 UML 沿用原有 blob 传输，按普通文件句柄校验共享窗口的范围。这个只写句柄不存像素，运行时以设备号和 inode 查找仍注册的 GPU backing。宿主共享视图和 guest 固定映射都使用实际 GPU FD。旧句柄在释放后也无法用普通 RAM 路径映射。 [OHOS 缓冲区](../runtime/display/native_gpu_buffer.cpp) · [映射与所有权](../runtime/memory/gpu_buffer_backing.cpp)

诊断设备在收到传输层的解除映射确认后，允许 Linux 随即提交的资源释放。guest 通过 DRM render node 同时映射两个 blob，分别写入并触发宿主 Vulkan 拷贝，等待 fence 后逐字核对原映射。释放一个 blob 后继续检查另一个，再用释放的槽位创建新 blob。 [诊断设备](../runtime/virtio/gpu_native_buffer_probe.cpp) · [guest 检查程序](../tools/rootfs/native-buffer-probe/guest.c)

使用本页 ARM64 guest 构建命令，保留已重放 OHOS overlay 的 `gpu-2d` 内核、预备好的 Kernarium 源码、BusyBox 和 UMLMinimal 的有效调试签名配置。用以下命令另建 worker 和 initramfs。装包沿用上述流程，staging 的 `app.json5` 保持默认，HAP 启动参数沿用 `--ps umlShell gpu-2d`。

```bash
cmake -S app/worker -B "$work/native-buffer-worker" \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DUML_KERNARIUM_SOURCE="$work/source" -DUML_OHOS_GPU_2D=ON \
  -DUML_OHOS_GPU_NATIVE_BUFFER_PROBE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/native-buffer-worker" --target uml_shell_worker
media="$work/native-buffer-media"
bash tools/rootfs/native-buffer-probe/build-initramfs.sh "$linux_ohos" "$busybox" "$media"
stage="$work/native-buffer-stage"
bash app/scripts/stage-shell.sh --ubuntu-system-only "$stage" "$work/kernel/vmlinux" \
  "$work/native-buffer-worker/libuml_shell_worker.so" "$media/initramfs.cpio.gz" \
  "$media/initramfs.cpio.gz" "$media/unused-disk.img.gz"
```

按测试 App PID 采集日志。当前检查应有五次 `guest_backing_map=1`、九次 `guest_vulkan_exchange=pass`、四次 `guest_backing_unmap=1`、四条 `guest_backing_release=`，以及 `UML_NATIVE_BUFFER_GUEST_PRIME=pass`、`UML_NATIVE_BUFFER_GUEST_SURVIVOR=pass`、`UML_NATIVE_BUFFER_GUEST_KMS_FLIPS=16` 和 `UML_NATIVE_BUFFER_GUEST_RESULT=pass`。第五个缓冲区继续保持在 KMS 上以供截图和显示 Surface 重建回归。同一份日志检查 DRM 控制队列是否报错。

2026-11-23 的 2in1 回归符合上述条件。签名 HAP 的 SHA-256 为 `69fbc47d15704d1fc9a9d1be7d47bccbd6f0fad787847b222d07f9c3bf093796`。SLG-W10 Pad 使用同一签名 HAP 重跑，也完成八次 Vulkan 读写、三次映射和解除，以及三次释放。Pad 的 DRM 控制队列未报错。

在同一 Pad 上增加 PRIME 回归。ARM64 guest 从 `renderD128` 将 host-visible blob 导出为 dma-buf，导入独立打开的 `card0` 后确认资源 ID、大小和内存类型一致。从 dma-buf 映射写入，按 DMA_BUF 的 CPU 同步接口交还访问权，经原 render node 提交宿主 Vulkan 交换并等待 fence。再从 dma-buf 和原 GEM 映射逐字核对宿主写回。诊断后端接受两个 DRM 文件触发的独立 context。签名 HAP SHA-256 为 `ac875447ec42449c8cd0aea407ae5c3e4aaf492e82b881ff242071f9b8698578`。PRIME、九次 GPU 交换、三次解除映射和三次资源释放通过，DRM 控制队列未报错。 [guest PRIME 回归](../tools/rootfs/native-buffer-probe/guest.c)

构建机回归覆盖普通文件映射、固定地址映射、越界、执行权限、两份分配的隔离和失效句柄。原有 GPU 2D、Virtio 输入、传输和 vsock 回归通过。 [构建机检查](../runtime/virtio/tests/check.sh)

现阶段验证的是 CPU 可映射的 NativeBuffer、Vulkan buffer 导入、guest 映射、fence 和解除，使用诊断提交指令触发宿主 Vulkan。后续 Venus 集成还需处理内存类型、长期映射、设备重置、Android Hardware Buffer 和呈现。

## Pad 上的 Mesa Venus

使用带 Venus 的 virglrenderer OHOS 构建。锁定 virglrenderer `e0a1caf3b147bb26dfe524dbb85ded1177e7e49e` 和 venus-protocol v1.1.3 `ca19b6358d7cc491bc3e4de76f04c6700876a8fa`。Meson 的 render server 和 worker 都选用同进程线程。OHOS 补丁改用 UML 的沙箱共享文件分配器创建命令环。代理核对文件类型和范围。独立进程模式仍使用原有 memfd 和 seals。 [依赖构建](../runtime/display/virgl-deps/build-virgl-deps.sh) · [共享文件补丁](../runtime/display/virgl-deps/virglrenderer-in-process-shmem.patch)

```bash
bash runtime/display/virgl-deps/build-virgl-deps.sh --venus "$ndk" "$work/venus-deps"
cmake -S app/worker -B "$work/venus-worker" \
  -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/ohos.toolchain.cmake" -DOHOS_ARCH=arm64-v8a \
  -DCMAKE_BUILD_TYPE=Release -DUML_KERNARIUM_SOURCE="$work/source" -DUML_OHOS_GPU_2D=ON \
  -DUML_OHOS_VIRTIO_VIRGL_PREFIX="$work/venus-deps/prefix" -DUML_OHOS_VIRTIO_VENUS=ON
cmake --build "$work/venus-worker" --target uml_shell_worker
bash tools/rootfs/venus-probe/build-media.sh "$busybox" "$work/venus-media"
bash app/scripts/stage-shell.sh --ubuntu-system-only "$work/venus-stage" "$work/kernel/vmlinux" \
  "$work/venus-worker/libuml_shell_worker.so" "$work/venus-media/initramfs.cpio.gz" \
  "$work/venus-media/initramfs.cpio.gz" "$work/native-buffer-media/unused-disk.img.gz"
```

沿用前文中的 HAP 签名、安装和启动步骤，选用 Pad，并保持调试配置 `NEED_OPENGL=1`。guest 介质固定 Mesa Venus 25.0.7，只启用 Virtio Vulkan ICD。程序创建实例，验证 driver ID，创建逻辑设备，从 ARM64 guest 映射两个内存对象、提交复制、等待 fence 并逐字核对结果。 [guest Vulkan 测试](../tools/rootfs/venus-probe/guest.c) · [Mesa Venus ICD 包](https://packages.debian.org/trixie/arm64/mesa-vulkan-drivers/filelist)

2026-11-23 在 SLG-W10 Pad 验证。原版 renderer 的命令环 memfd 在代理侧 `fstat` 得到 `EACCES`。换用沙箱共享文件后，Mesa 协商 Venus wire format 1、发现 `Virtio-GPU Venus (Maleoon 920)` 并创建 Vulkan 逻辑设备。

该 Pad 的普通与专用 Vulkan buffer 分配均通过 `vkGetMemoryNativeBufferOHOS` 导出测试，确认导出 FD 的读写和 Vulkan 内存映射指向同一块存储。采用同一接口为 Venus 提供可映射设备内存。renderer 以独立类型传递 NativeBuffer 的 FD，运行时核对长度后复用 UML 的共享 GPU backing。原有命令环继续使用沙箱文件。 [NativeBuffer 导出](../runtime/display/tests/host-gpu/vulkan_native_buffer_check.c) · [设备内存补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-memory.patch)

签名 HAP SHA-256 为 `3cc5633f5496983b1732aae7ce46d4b4603f750205aeed1634f8a7debbc93917`。Mesa Venus 创建两个 16 KiB `VkBuffer`，映射内存并执行四轮 GPU 复制，fence 和逐字比对均通过，DRM 控制队列未报错。

同一 Pad 的图像回归用 Mesa Venus 在 16×16 RGBA8 图像上执行 render pass，等待 Vulkan fence 后核对四条色带。像素读回后交给 640×480 KMS dumb framebuffer，NativeWindow 首帧提交成功，截图也核对到四色。签名 HAP SHA-256 为 `4f946d27b45d0cac5228637851234c15c311d6d6770327e5abe12179a94e9ee9`。此用例验收离屏渲染和现有 KMS 显示链路。 [KMS 测试路径](../tools/rootfs/gpu-probe/kms_scanout.c)


### NativeBuffer 作为 Venus VkImage 的专用内存

Pad 上，直接为 BGRA8 VkImage 分配 Vulkan 导出内存会触发驱动把格式 `0` 交给 NativeBuffer 分配器，分配失败。由 OHOS 分配明确格式的 BGRA8/RGBA8 NativeBuffer，再用 `VkImportNativeBufferInfoOHOS` 专用导入，两个格式都可绑定为 Venus 的线性 VkImage。调试 renderer 对符合条件的图像用原生分配查询实际长度与允许的内存类型，并在 `vkAllocateMemory` 再核对同一契约。原生对象跟随 renderer 的设备内存释放。 [Renderer 补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-images.patch) · [OHOS 分配回调](../runtime/virtio/gpu_virgl.cpp)

本机 NativeBuffer 图像允许的 Vulkan 内存类型为缓存型非一致内存。Mesa Venus 25.0.7 在 guest 侧移除其 HOST_VISIBLE 标志，并继续以 DEVICE_LOCAL 提供这种图像。线性图像回归选择该设备本地类型，通过 GPU 拷贝到已有的可映射 VkBuffer 执行验证。在 guest 正常完成 Vulkan fence 和资源销毁后，宿主直接读取原生分配中的首尾像素，核对实际通道顺序。此路径保留 guest 原有的内存类型及外部内存扩展协商。 [Mesa Venus 内存类型筛选](https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-25.0.7/src/virtio/vulkan/vn_physical_device.c#L711-752)

复现沿用前文的 Venus 依赖、worker 和签名步骤。给 worker 增加 `-DUML_OHOS_VENUS_NATIVE_BUFFER_IMAGE=ON`，guest 介质使用 `bash tools/rootfs/venus-probe/build-media.sh --linear-image "$busybox" "$work/venus-image-media"`。按启动日志同时核对 `UML_VENUS_NATIVE_IMAGE_LAYOUT`、`UML_VENUS_NATIVE_IMAGE_RENDER=pass` 和 renderer 的 `native_image_pixels`。 [ARM64 guest 图像测试](../tools/rootfs/venus-probe/guest.c)

2026-11-23，SLG-W10 Pad（Maleoon 920，API 26），签名 HAP SHA-256 为 `2d630eba6f38a3b932f439ef63e24ed18877b072207e95781b4b169819fde3bb`。两种 640×480 线性图像的 Vulkan 及 NativeBuffer 步长均为 2560，偏移 0，分配大小 1,228,800。每种图像完成四次 GPU 颜色写入后逐轮核对对角像素。宿主从两块原生内存读取的末帧红色分别为 `ffff0000` 和 `ff0000ff`。原有四轮 buffer 复制、离屏着色和 2D KMS 用例通过，DRM 控制队列无错误。

设备本地图像的 PRIME 交接与首帧呈现已经在下文验证。持续更新源图像还需要完整的生产和复用同步。

### Linux Vulkan swapchain 能力

同一 Pad 上独立执行 `VK_EXT_headless_surface` 用例。Mesa Venus 可创建 surface，物理设备报告 foreign queue 和 semaphore FD，DMA-BUF、DRM format modifier 与 swapchain 扩展均未报告。请求 `VK_KHR_swapchain` 的 `vkCreateDevice` 返回 `VK_ERROR_EXTENSION_NOT_PRESENT`。Mesa 25.0.7 的 Linux Venus WSI 以 DMA-BUF 和 DRM format modifier 为前提。现有 NativeBuffer backing 已通过图像绘制、读回和 KMS 首帧。Linux 窗口系统交换链与 Android Hardware Buffer 的图像共享、呈现和同步仍待接入。 [Mesa 的扩展选择](https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-25.0.7/src/virtio/vulkan/vn_physical_device.c#L894-959) · [headless 用例](../tools/rootfs/venus-probe/headless.c)

本次签名 HAP SHA-256 为 `44be04a74c9410e20391cc282370530be95ab79d87e4d5982a86108c042eb955`。同一次启动在记录 headless 能力后继续执行离屏渲染和 KMS 用例，均通过。

### NativeWindow 图像互操作

调试 HAP 开启 `UML_OHOS_HOST_GPU_CHECK`。每种模式从新的 App 进程启动，等待 XComponent 的 surface 创建。GPU 检查在 App 的原生异步任务中运行。

```bash
for mode in direct linear copy allocate export; do
  "$hdc" -t "$target" shell aa force-stop app.hackeris.umlminimal
  "$hdc" -t "$target" shell aa start -b app.hackeris.umlminimal -a EntryAbility --ps umlVulkanWindow "$mode"
  pid=$("$hdc" -t "$target" shell pidof app.hackeris.umlminimal | tr -d '\r')
  for attempt in {1..10}; do
    "$hdc" -t "$target" shell hilog -x -P "$pid" -T UmlVulkanWindow >"$work/window-$mode.log"
    if rg -q 'exit=' "$work/window-$mode.log"; then break; fi
    sleep 1
  done
  rg 'UML_VULKAN_WINDOW_(EXTERNAL_)?RESULT|image_memory|exit=' "$work/window-$mode.log"
done
```

2026-11-23，SLG-W10 Pad（Maleoon 920，API 26）。NativeWindow 分配的 640×480 RGBA8 图像可作为 Vulkan 颜色附件，支持 optimal 和 linear tiling。线性图像的 Vulkan 步长为 2560 字节，偏移为 0，与 NativeWindow 一致。查询结果 `external=0x7` 表示该格式和用法支持专用的外部图像导入与导出。

直接渲染、线性直接渲染和一次 GPU 复制三种模式各通过 16 帧。每种模式轮换 5 个缓冲区，收到 11 个可供 Vulkan 导入的复用 fence FD，并给 NativeWindow 传了 16 个渲染完成 fence FD。截图核对了两种直接渲染模式的四色。调试 HAP SHA-256 为 `f19ca846e4b89501a26d04ae737a120967fe940a57a869e77ca6136ebfbaa5e9`。 [宿主探针](../runtime/display/tests/host-gpu/vulkan_native_window_check.cpp) · [NativeWindow 接口](https://developer.huawei.com/consumer/en/doc/harmonyos-references/capi-external-window-h/)

同一 Pad 的 `allocate` 模式通过 `OH_NativeBuffer_Alloc` 在窗口队列之外分配线性图像，用专用 Vulkan 内存导入并通过 `OH_NativeWindow_NativeWindowAttachBuffer` 将图像交给显示队列。初次试验里，队列在首次重新请求缓冲区时替换了外部图像。队列的消费者增加了硬件合成的 usage 位，分配使用的 usage 777 与队列实际使用的 1801 不一致。探针改为获取窗口实际分配的 usage，再分配外部图像，无需硬编码这个位。 [OpenHarmony 队列的回收逻辑](https://github.com/openharmony/graphic_graphic_surface/blob/master/surface/src/buffer_queue.cpp)

修正后通过 16 帧，5 个外部分配的缓冲区按序号复用 11 次，导入 11 个显示端返回的 fence FD，交给显示端 16 个 Vulkan 渲染完成 fence FD。外部图像为 640×480 RGBA8，分配大小 1,228,800 字节，线性步长 2560、偏移 0，末帧截图核对四色。探针逐帧等待 Vulkan 提交完成，显示侧同步使用真实 FD。该测试用于验证资源复用与同步语义。签名 HAP SHA-256 为 `bd476f961a5195e7eece08d19d35777d4508b95966553528aa2377d278df7d96`。同一 HAP 重跑了 `direct`、`linear` 和 `copy`，结果一致。

`export` 模式查询到外部图像特性 `0x7`。专用 VkImage 的内存需求为 0 字节，`memoryTypeBits=0x3`。按该查询值申请专用导出内存后，Pad 成功绑定 VkImage 并通过 `vkGetMemoryNativeBufferOHOS` 取得 640×480 RGBA8、步长 2560、偏移 0 的 NativeBuffer。图像在 GPU 上绘制，配合 1 个渲染完成 fence FD 直接提交到 NativeWindow，截图颜色和顺序一致。签名 HAP SHA-256 为 `bfa66cfb85e91d0f2a0d71e1692011c791f5d85845a34d4c647d575e27e74b1d`。 [Vulkan 专用内存分配](https://docs.vulkan.org/refpages/latest/refpages/source/VkMemoryAllocateInfo.html)

直接导出的缓冲区 usage 为 257。与 `allocate` 的连续回归相比，这次覆盖了单帧导出和提交。当前已验证的连续直显路径仍采用按队列 usage 分配 NativeBuffer，再由 Vulkan 专用导入。Virtio 已用下述 KMS 诊断运行一次 GPU 复制的呈现路径。Venus renderer 的图像接入仍需保留 NativeBuffer 引用及布局，并转移渲染和复用 fence。Linux WSI 的图像共享和 modifier 语义以独立回归验收。

### KMS blob 翻页

NativeBuffer 诊断 worker 现在验证 ARM64 guest 的 `SET_SCANOUT_BLOB` 和 `RESOURCE_FLUSH`。App 通过既有双向显示通道发布 XComponent 的 surface ID。worker 导入与 guest 共享的线性 BGRA8 blob 和 NativeWindow 缓冲区，提交一次 Vulkan 图像复制。渲染完成的 SYNC_FD 交给显示队列，显示端返回的 SYNC_FD 由 Vulkan 导入。worker 最多保留三组 Vulkan 提交资源，在重复使用槽位时回收。App 仅接收新 surface 的首帧通知，原有 CPU 帧的确认序号独立维护。 [GPU 呈现](../runtime/display/vulkan_blob_scanout.cpp) · [诊断设备](../runtime/virtio/gpu_native_buffer_probe.cpp)

沿用前文的 NativeBuffer 调试 worker、`build-initramfs.sh`、签名和 `--ps umlShell gpu-2d` 启动流程。用 `UMLBlobScanout` 同时核对宿主提交和 guest KMS 日志。2026-11-23 在 SLG-W10 Pad（Maleoon 920、API 26）验收，签名 HAP SHA-256 为 `f9fda8c23317cd32e1071ca8ca9d46a22e692210e9d0342bad0dfb70c3bf367b`。guest 的两个 640×480 ARGB8888 framebuffer 通过一次模式设置和 15 次翻页交替选择。worker 提交了 16 次 GPU 复制，使用四个 NativeWindow 目标缓冲区，导入 12 个回收 fence FD，交给显示端 16 个完成 fence FD。末帧截图中的绿、蓝、白、红色带顺序一致。guest 释放了被换出的 framebuffer，DRM 控制队列未报错。移除并恢复 XComponent 后，worker 在同一个 guest 会话把当前 blob 提交到新的 surface，截图再次核对了四色。

这批验收采用内容保持固定的 guest 共享缓冲区。显示端的复用已纳入验证。Venus 后续要把实际 VkImage 及渲染完成 fence 接入，并让 guest 生产者在再次写入前收到源图像已用完的同步信号。 [ARM64 KMS 用例](../tools/rootfs/native-buffer-probe/guest.c)

### Venus 图像经 PRIME 到 KMS

同进程 renderer 在 `UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE=ON` 时提供 BGRA8/RGBA8 单面 `DRM_FORMAT_MOD_LINEAR` 的专用图像导出。驱动线性图像查询给出 Vulkan 图像限制，OHOS NativeBuffer 的实际格式、分配长度、步长和可选内存类型在图像创建与专用分配时核对。Guest 的 DRM modifier 和 DMA-BUF 请求在 renderer 内转换为 NativeBuffer 导入，guest PRIME 使用原有 Linux DRM 文件描述符。跨 guest 进程导入的验证见后文。 [PRIME renderer 补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-prime.patch) · [Khronos DRM format modifier](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_image_drm_format_modifier.html)

沿用 Venus 图像 worker 构建和签名流程。Guest 介质由 `bash tools/rootfs/venus-probe/build-media.sh --prime-image "$busybox" "$work/venus-prime-media"` 生成。未修改的 Mesa Venus 25.0.7 查询 modifier 与专用导出能力，校验未知 modifier 的拒绝，创建两种 640×480 设备本地图像并各完成四轮 GPU 写入。最后一轮向 foreign queue 释放图像所有权，等待 Vulkan fence 后用标准 `vkGetMemoryFdKHR` 导出。DRM `card0` 导入得到与 renderer 一致的 Virtio 资源 ID。Vulkan 图像、内存以及导出的 FD 释放后，由 KMS GEM 引用继续保留资源。renderer 对应的 Virtio 资源独立持有 NativeBuffer 引用。 [ARM64 guest PRIME 用例](../tools/rootfs/venus-probe/guest.c) · [Virtio 接收和呈现](../runtime/virtio/gpu_virgl.cpp)

2026-11-23 在 SLG-W10 Pad（Maleoon 920，API 26）验收，签名 HAP SHA-256 为 `854053a7d91c180bff17b35128564a0e9cb1faee670558bce9887dadae37d16c`。BGRA8 的资源 10 经 KMS 模式设置触发 `SET_SCANOUT_BLOB` 和 `RESOURCE_FLUSH`。宿主以一次 GPU 复制将实际 VkImage 的 NativeBuffer 提交给显示队列，与 Vulkan renderer 所在设备之间通过已完成的 guest fence 和队列所有权转移交接，送往显示端使用 GPU 导出的完成 fence FD。Surface 重建后，应用进程和 guest 保持运行，worker 从同一资源重新提交。两张截图均核对到红色。RGBA8 的资源 11 通过 PRIME 导出和 DRM 导入。DRM 控制队列未报错。

该次签名包中的 headless 用例发现 DMA-BUF、modifier 与 swapchain 扩展，`vkCreateDevice` 成功，`vkCreateSwapchainKHR` 返回 `VK_ERROR_FORMAT_NOT_SUPPORTED`。后续对 Mesa WSI 图像参数和 NativeBuffer 分配长度的修正见下节。

### Venus KMS 翻页与源图像复用

启用 Venus 图像呈现的后端提供 `VIRTIO_GPU_F_UML_SCANOUT_FENCE`。协商后，guest 为 HOST3D 主平面使用标准 Virtio 带 fence 的 `RESOURCE_FLUSH`。宿主把 Vulkan 复制完成的 SYNC_FD 交给显示消费者，Virtio worker 通过同一 sync file 的副本等待就绪，再完成请求。扫描输出使用单独的 guest DMA fence context，内核等宿主读完源图像后，才把翻页事件和 KMS out-fence 排到下一次 vblank。渲染器的普通 fence 和超时不会完成正在读取的扫描输出请求。 [内核补丁](../kernel/mainline-6.18/ohos-patches/drm-virtio-wait-for-UML-host-image-reads-before-completing-flips.patch) · [宿主事件调度](../runtime/virtio/gpu_fences.cpp) · [Linux sync file](https://docs.kernel.org/driver-api/sync_file.html)

用包含该补丁的 `gpu-2d` 内核，按前节构建并签名。以 `bash tools/rootfs/venus-probe/build-media.sh --prime-flips "$busybox" "$work/venus-flips-media"` 生成 guest 介质。用例让未修改的 Mesa Venus 在两张 640×480 BGRA8 VkImage 上交替重绘，经 PRIME 导入 KMS。每帧先等待 Vulkan producer fence，再执行 modeset 或带标准 `OUT_FENCE_PTR` 的非阻塞 DRM atomic commit。Guest 等到 KMS out-fence 才重新取得上一张已换下的图像并写入。 [guest 验收用例](../tools/rootfs/venus-probe/guest.c)

2026-11-23 在 SLG-W10 Pad（Maleoon 920、API 26）完成 120 帧，用时 2017 ms。119 次非阻塞翻页全部收到 out-fence。资源 10 和 11 交替提交，宿主记录 120 次 GPU 复制、120 个源图像完成 FD、120 个显示完成 FD，以及 3 个窗口缓冲区的 117 次带 acquire FD 的复用。末帧截图四处采样均为品红色，DRM 控制队列未报错。签名 HAP SHA-256 为 `38210ff8975921c94157b82b8e5d98ceee7620696a6a5edea8b3c37072aec4ce`。

此用例在 guest 侧逐帧等待 Vulkan producer fence。

### Venus 显式生产者 fence

`bash tools/rootfs/venus-probe/build-media.sh --prime-explicit "$busybox" "$work/venus-explicit-media"` 生成验收介质。三张 BGRA8 Vulkan 图像在同一个 CRTC 上循环使用。在当前图像扫描输出时，guest 提交另外两张图像的渲染命令，通过 timeline semaphore 保持待执行。每份提交的 Vulkan fence 导出为 SYNC_FD，经 DRM 主平面的 `IN_FENCE_FD` 执行非阻塞翻页。每批第一笔翻页提交后，先验证生产者与 KMS out-fence 均处于等待状态，再释放 timeline semaphore。每笔 KMS 翻页仍以各自的 out-fence 确认完成。 [测试程序](../tools/rootfs/venus-probe/guest.c) · [Vulkan fence 导出](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetFenceFdKHR.html) · [Linux DRM 显式 fence](https://docs.kernel.org/6.7/gpu/drm-kms.html#explicit-fencing-properties)

测试进程启用 Mesa Venus 自带的 `venus_implicit_fencing=true`，让 stock ICD 导出 SYNC_FD 时保留待完成状态。该选项同时影响 Mesa WSI 的隐式同步策略。这里的验证范围是直接 KMS 的显式 fence。

2026-11-23，SLG-W10 Pad 上完成 120 帧、119 个有效的 KMS out-fence。60 批验证了 KMS 在生产者 fence 未完成期间保持等待，实测同批最多两个 Vulkan 生产者 fence 同时在途。宿主收到三张图像交替产生的 120 次带有效源完成 FD 的呈现。最终截图在四处取到品红色，DRM 控制队列无错误。签名 HAP SHA-256 为 `d4ba58315d969be57853a26a5d50e5a23b8bff613f7e17250ff40c65cf97d84a`。

### Venus 静止帧恢复

宿主 Vulkan 呈现器将扫描输出复制到宿主持有的 GPU 图像。有窗口时，同一提交再将这份图像复制到 NativeWindow。源图像完成 fence 随提交返回，Surface 重建时从宿主持有的图像恢复画面。缓存按输出尺寸分配，由未完成的 GPU 提交保留旧分配的引用。 [Vulkan 呈现器](../runtime/display/vulkan_blob_scanout.cpp)

2026-11-23 在同一台 Pad 上完成 120 帧和 119 个 KMS out-fence，120 次窗口提交均有源图像完成 FD。末帧为 640×480 品红色。在同一 guest 和 App 进程内销毁并重建 Surface，以及切后台后返回前台，两次均从宿主恢复末帧，中心截图区域逐像素一致，guest 未提交新帧。签名 HAP SHA-256 为 `2682336bf9e3ce5061b143de6682b2e05ac869e37e766d582fb750664a0bf499`。

### Venus KMS 运行中切换分辨率

`bash tools/rootfs/venus-probe/build-media.sh --prime-modeset "$busybox" "$work/venus-modeset-media"` 生成验收介质。用例在同一 DRM fd 和 Vulkan 设备上依次选择 640×480、1280×720、640×480。每段使用独立的图像对，切换并完成新一轮翻页后释放旧图像。每段末帧暂停在控制台提示 `UML_VENUS_MODE_SETTLED`，在 HarmonyOS 诊断应用收到 `umlInput=n` 后继续。宿主帧通知在同一 Surface 的呈现尺寸变化时再次发送实际尺寸。

2026-11-23 在同一台 Pad 上，三段各完成 120 帧及 119 个 KMS out-fence。宿主在同一 Surface 上收到三次尺寸通知及 360 次带源完成 FD 的 GPU 呈现，DRM 控制队列无错误。三张截图四处采样分别为品红、红、绿。沿用同一 `gpu-2d` 内核产物。签名 HAP SHA-256 为 `2704b73b453f597ff3dde4fac16399aa8ed9af835c9a56c3548eb2d7e0238154`。

同一 worker 通过 Weston 720p 混合回归。OpenGL 和 Vulkan 分别完成 600 帧和 360 帧，Vulkan 仍有三个提交 fence 可同时在途。宿主收到 605 次带源完成 FD 的 Virgl 呈现，最终截图复核五种颜色。签名 HAP SHA-256 为 `034591f732237b62d092f1606cd9ca2405bb87965aafbf0f48c9aa0a09e7eacc`。

### Mesa WSI 交换链图像

Mesa 25.0.7 的 WSI 在线性图像查询和创建时使用 `VK_IMAGE_CREATE_ALIAS_BIT`，也允许应用只声明 `TRANSFER_DST`。renderer 现在用同一套格式、用法和标志检查处理查询与创建，保留 alias 标志，仍采用宿主驱动确认的线性图像限制。平台分配的图像通过句柄共享，按 NativeBuffer 的实际长度报告给 guest。图像 blob 拒绝 CPU 映射，普通 host-visible blob 保留 16 KiB 的映射对齐检查。 [Mesa WSI 图像创建](https://sources.debian.org/src/mesa/25.0.7-2%2Bdeb13u1/src/vulkan/wsi/wsi_common.c/) · [Vulkan 图像标志](https://docs.vulkan.org/refpages/latest/refpages/source/VkImageCreateFlagBits.html) · [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-wsi.patch)

`--prime-flips` 介质先查询带 alias 标志的线性 modifier，再由未修改的 Mesa 在 headless surface 上实测两组参数。1×1 RGBA8 使用 `TRANSFER_DST`，640×480 BGRA8 另加 `COLOR_ATTACHMENT`。每组执行 16 次图像获取、GPU 写入和队列呈现，然后在同一 guest 中运行 120 帧 KMS 翻页。Headless present 用于验收 Vulkan API，实际显示输出由 KMS 用例核对。 [WSI 回归](../tools/rootfs/venus-probe/headless.c) · [介质入口](../tools/rootfs/venus-probe/build-media.sh)

2026-11-23，SLG-W10 Pad（Maleoon 920、API 26）两组交换链各呈现 16 帧。宿主在释放图像时核对了末帧起止像素，分别为 RGBA8 `ff4080ff` 和 BGRA8 `ffff8040`。同一包完成 120 次 KMS GPU 复制和 119 次带 out-fence 的翻页。签名 HAP SHA-256 为 `f95ad12618c24cb073eed627fd346da593ebea2114e3587d5ea86210bc827645`。

Wayland 交换链还要把图像作为 DMA-BUF 交给 compositor。跨进程 Vulkan 导入已在下文验证。实际 Wayland compositor 的硬件合成、格式组合和生产者同步仍需验收。 [Mesa Wayland WSI](https://sources.debian.org/src/mesa/25.0.7-2%2Bdeb13u1/src/vulkan/wsi/wsi_common_wayland.c/)

### Venus 图像跨 guest 进程导入

原版 Mesa 在导入 DMA-BUF 时，先通过 DRM PRIME 获得 Virtio 资源，再从 renderer 查询内存类型和长度。OHOS 后端为已导出的资源持有同一 NativeBuffer 的引用。只有已关联到消费方 Venus context 的资源才能按此路径查询和导入。消费方在自己的 Vulkan 设备上查询实际 NativeBuffer 属性，核对格式、尺寸、步长、长度和内存类型，随后用专用 NativeBuffer 导入绑定图像。消费方的 Vulkan 内存有独立的 NativeBuffer 引用。 [Mesa Venus 内存导入](https://sources.debian.org/src/mesa/25.0.7-2%2Bdeb13u1/src/virtio/vulkan/vn_device_memory.c/) · [renderer 补丁](../runtime/display/virgl-deps/virglrenderer-in-process-native-import.patch)

用 `bash tools/rootfs/venus-probe/build-media.sh --prime-share "$busybox" "$work/venus-prime-share-media"` 生成验收介质，沿用前节内核和签名流程。两个独立 guest 进程各自创建 Vulkan 实例与设备。生产方在 GPU 写入两种 640×480 线性图像并释放队列所有权，销毁自己的 VkImage 和 VkDeviceMemory 后才通过 UNIX socket 发送 DMA-BUF。消费方用标准 `vkGetMemoryFdPropertiesKHR` 和 `VkImportMemoryFdInfoKHR` 导入，执行 GPU 读回并比较两个对角像素。生产者通过已完成的 Vulkan fence 交接。 [guest 用例](../tools/rootfs/venus-probe/guest.c)

2026-11-23，SLG-W10 Pad（Maleoon 920、API 26）。生产者 PID 37 和消费者 PID 38 分别通过 BGRA8、RGBA8，两种格式的首尾像素分别为 `ffff0000` 和 `ff0000ff`。同一包中的两组 headless 交换链和 120 帧 KMS 回归也通过，119 次翻页均收到 guest out-fence。宿主复制完成的 SYNC_FD 有 119 次返回有效 FD，1 次在导出时已完成。签名 HAP SHA-256 为 `78c98701d22d5a78f8da8cd3158d634234f5e3a39ccd11479c198a418dd1a4a5`。

## 图形接入剩余验收

| 批次 | 需要通过的验收 |
| --- | --- |
| Virtio 图像呈现 | Pad 已通过 Venus 和 Virgl 的 KMS 翻页、源图像复用和 Surface 静止帧恢复。Venus 直接 KMS 已通过运行中切换分辨率和显式 producer fence。Virgl 已通过 GBM 帧缓冲局部区域裁剪及显式 producer fence。Linux Virtio-GPU 驱动解绑和重绑已通过。Virgl 和 Venus 已通过平台传输断开和重连。构建机通过持有异步请求时的重连，真机还有物理 GPU 工作尚未完成时的重置待验收。 |
| Linux 桌面 | Pad 已通过 Mesa GLES 3.1 和 OpenGL 3.1 的着色器和 fence，以及 Weston 上桌面 OpenGL 3.1 与三帧并行的 Vulkan BGRA8 窗口混合呈现。实测输出包括 640×480 和 1280×720，720p 已验证窗口重建和前后台恢复。Alpine Xfce 已通过 OpenGL、OpenGL ES 和原版 Mesa 的 XCB/Xlib Vulkan 窗口。XCB 混合长测完成 15,000 个 Vulkan 帧并持续呈现超过 13 分钟。相同混合负载下，Xfce 通过 640×480、1280×720、640×480 的双向模式切换。同一 PRIME 源的双 Virgl 上下文读取通过逐像素校验。后续覆盖更广格式、Wayland 合成器运行中切换分辨率和 GPU context 丢失。当前 `gpu-2d` 配置启用基础 KMS 格式，扩展格式由支持对应格式的 3D 构建启用。 |
| Android 图形 | 对齐 r28 的 Virgl/GLES、Venus Vulkan HAL、gralloc/minigbm 与 composer。验证 AHB 跨 API 导入、原生缓冲区同步、RGBA/RGBX 扫描输出和 SurfaceFlinger 持续合成。沿用 r28 的呈现及 AHB 验收程序。 |
| 产品回归 | Pad 上已通过 Weston 720p 混合负载的 10 分钟持续运行。Ulix 3D worker 与发行版 Mesa 已接入常规桌面安装流程。Pad 已核对 Alpine 全新安装后 OpenGL、OpenGL ES 和 Vulkan 三个窗口同时出图，保留数据重启后的 GLES 和 Vulkan 也通过截图复核。早期 `SUBMIT_3D` 错误在复测中未出现。还需覆盖真实应用、分辨率变化、目标设备、设备丢失与显存回收，并用对应的 conformance 用例确认可对外声明的能力。 |

Kernarium 的 Linux WSI 只通告可实际交换的线性布局，Android 则在自身 HAL 和 gralloc 上验收 `VK_ANDROID_native_buffer` 与 AHB。HarmonyOS 的 Vulkan NativeBuffer 与 guest dma-buf 均已有各自的实测路径，接入时需要保证它们指向同一图像且跨队列顺序正确。Kernarium 的 Android 内核启用 `CONFIG_DRM_VIRTIO_GPU_STANDARD_FORMATS`，其中 RGBA/RGBX 对应 DRM 的 ABGR8888/XBGR8888。 [Kernarium 图形契约](https://github.com/imxieyi/Kernarium/blob/93b26e2c51e10bbdc3281841cf634c44306688dd/docs/graphics.md#android-guest-requirements) · [Kernarium Android 内核配置](https://github.com/imxieyi/Kernarium/blob/93b26e2c51e10bbdc3281841cf634c44306688dd/kernel/mainline-6.18/config/android.fragment#L263)

当前 `app/guest/android/first-stage.tsv` 构建配置用于启动验证。Android 图形构建需要加入 Virtio-GPU DRM/KMS，并按 r28 的内核配置核对标准扫描输出格式、sync file 和 DMA-BUF heap。 [本仓库的内核构建配置](../kernel/mainline-6.18/build-disk-kernel.sh) · [r28 内核配置](https://github.com/imxieyi/Kernarium/blob/1.0b15-release/kernel/mainline-6.18/config/android.fragment)
