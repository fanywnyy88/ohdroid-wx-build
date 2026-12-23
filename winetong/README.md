# WineTong

WineTong（`app.hackeris.winetong`）声明 HarmonyOS arm64 的 `phone`、`tablet` 和 `2in1`。UML 在 App 进程内的专用 `uml-launcher` 线程运行。它从独立的 x86 UML 切片启动 Ubuntu amd64，由 Wine 运行 PE32+ 和 PE32 程序。Weston 用 Pixman 合成桌面，通过 DRM/KMS 和 Virtio-GPU 2D 显示到应用的 XComponent。Wine Explorer 虚拟桌面连接 Weston 提供的 XWayland。guest 使用预编译 AArch64 gadget，宿主执行签名的 AArch64 内核和运行时。 [Weston 运行说明](https://wayland.pages.freedesktop.org/weston/toc/running-weston.html)

`guest/` 维护 Wine 专用镜像。Ubuntu 26.04.1 LTS amd64 镜像从 WineHQ Resolute 仓库安装 Wine 11.0 正式版，固定为 `winehq-stable:amd64=11.0.0.0~resolute-1`。WineHQ 的 amd64 包同时携带 x86-64 和 i386 Windows 模块，32 位程序经 WoW64 运行，介质不安装 `wine32:i386`。启动脚本以独立非 root 用户创建 Wine prefix，然后打开 Wine Explorer 虚拟桌面。应用由 `WINETONG_READY` 标记和实际 scanout 确定桌面就绪。

当前产品媒体已在 Pad 上验证：全新安装后 `wine-11.0` 进入桌面，PE32 程序从 Z 盘启动并在任务栏出现，无窗口保活程序不显示窗口。D3D/DXVK 矩阵仍待在 Wine 11 上复验。

WineTong 按设备选择 worker 构建。默认 worker 使用无 JIT gadget。具备 JIT 授权的设备可以构建 FEXCore worker，两种包共用内核、Ubuntu 镜像和 Wine 原包。 [FEXCore 构建与真机验证](../docs/winetong-jit.md)

驱动层补齐 Vulkan 能力并用上游 DXVK 验收的实施顺序和通过条件见 [D3D9、D3D10 和 D3D11 适配方案](../docs/winetong-vulkan-compatibility.md)。

## 启动器与桌面

新安装默认跟随系统主题，设置可固定浅色或深色。窄窗口使用底部导航和单列应用库，宽窗口使用侧栏、应用卡片和文件盘符栏。文件页优先导入整个文件夹，保留目录结构。导入后可以逐级浏览、运行 EXE 或将其加入应用库。应用库还可以扫描 Windows 开始菜单。

从开始菜单扫描入库的快捷方式会保存启动参数和工作目录。指向同一个 EXE 的快捷方式可以按不同参数或工作目录分别入库。原有应用库记录可直接读取。重新扫描可加入带完整启动配置的快捷方式。工作目录需要能解析且与目标 EXE 位于同一授权盘。

文件页可以新建目录，在 C、Z 盘之间复制或移动文件和目录，在 Wine Explorer 中打开当前目录，并按 `.lnk` 的目标、参数和工作目录启动程序。跨盘移动先复制完整目录，再删除未发生变化的源。目标有同名项时会报告冲突。

应用库可扫描 Windows 快捷方式和 Z 盘的便携程序，也可隐藏项目并从「已隐藏」恢复。prefix 就绪后，「内建」分类自动加入 Wine 自带的文件管理器、记事本、winecfg、regedit、任务管理器、控制面板等程序；内建项不能隐藏或移除。「启动设置」保存参数、工作目录、Windows 版本和 Direct3D 后端。「自定义启动一次」临时替换参数、目录和后端。Windows 版本使用原版 Wine 的 AppDefaults，在启动时按 EXE 文件名应用，同名文件共用设置。GPU 构建可以提供 WineD3D 的 OpenGL、Vulkan 档位。设置通过 guest 控制通道应用到启动的应用进程。

「运行中」在 guest 的 `/proc` 中按 `WINEPREFIX` 和 EXE 命令行枚举 Wine 进程，不再依赖 Wine 侧的进程助手。用户应用可以单独结束，虚拟桌面、会话锚点和常驻服务受保护；结束前按 Linux PID 与 `/proc/<pid>/stat` 启动时间核对，避免 PID 复用误杀。guest 控制协议为 v3，产品磁盘在装配时需要重建静态 `winetong_ctl`。

Wine 桌面退出后 guest 会关闭，启动器显示「Wine 已退出」并可直接重新启动。设置页的「引擎」卡提供两个操作：「重启 Wine 引擎」停止当前会话并启动新会话，保留 guest 系统盘和 C 盘文件；「重置 Wine 引擎」删除 guest 系统盘、C 盘目录、应用库和图标缓存，下次启动重新复制镜像并初始化 prefix，应用设置保留。停止请求经 UML 管理通道发送 `poweroff`，guest 的 `/sbin/poweroff` 先同步再关机。引擎启动期间两个按钮禁用并显示「引擎正在启动…」；重启或重置从发起停止到新会话进入桌面（或失败、结束）只允许一个请求，按钮在此期间显示「正在处理…」。worker 的退出事件按会话代次只处理一次，替换会话在下载目录授权等异步步骤挂起时不会被旧 worker 的退出重复触发。停止请求失败而 worker 仍在运行时，状态显示「启动失败」，诊断卡提示退出应用后重新打开。宿主缺少 FEAT_LSE 时 worker 在内核入口前以 `errno=95` 退出，诊断卡提示处理器不支持。缺少 FEAT_LSE2 的设备照常运行：引擎对非对齐的锁定操作数改用 split lock，见 [WineTong JIT](../docs/winetong-jit.md)；`winetong/tests/atomic-probe.c` 从四个线程检查这类指令，结果写入程序旁的 `atomic-probe-result.txt`。

进入桌面后隐藏系统栏。触摸默认使用触控板方式：单指滑动只移动光标，轻点左键，长按右键，双击后按住再移动才拖拽，双指滚动。设置里可切换到直接触控，手指落点就是光标落点，移动超过小阈值才开始拖拽。触控板作为 guest 的相对鼠标设备注入，直触使用绝对指针设备。悬浮工具条收起为 44 vp 圆球，展开为 40 vp 圆形图标按钮组成的黑色半透明胶囊，位于右上角 40% 屏高处，可拖动；展开后可返回启动器或切换键盘和触控板。系统返回也可回到启动器。触控板速度的所有档位统一按 1.5 倍映射，默认档位为 1.0×，在进入桌面时读取；高分辨率模式和 Windows 界面缩放在下一次启动 Wine 时生效。屏幕方向遵循系统设置，Wine 会话在旋转前后保持同一分辨率。

默认使用低分辨率模式：Wine 桌面按面板宽高的一半渲染，Windows DPI 固定为 96，宿主把画面放大到面板。固定像素字体的程序因此不会出现编辑文字远小于菜单的问题，代价是画面轻微变软。

「高分辨率模式」开关恢复原方案：桌面使用面板原生分辨率，并应用「Windows 界面缩放」。缩放默认 200%（192 DPI），可选 100%、125%、150%、175%、200%、225%、250%、300%、350% 或 400%，此时开关下方显示缩放选项。WineTong 在每次启动 Explorer 前把 LogPixels 写入当前 prefix。关闭该开关时缩放选项不显示，LogPixels 固定为 96。

「CPU 核数」默认 4，在 1 到 8 之间选择，决定下一次会话的 vCPU 数，启动时由 worker 以 `ncpus=` 传给 guest。产品内核按 `CONFIG_NR_CPUS=16` 编译，实际在线数以 `WINETONG_CPU_COUNT` 报告。「内存」默认 4 GiB，提供 512 MiB、1 GiB、2 GiB、3 GiB、4 GiB，决定下一次会话的 guest RAM，实际可用内存以 `WINETONG_MEMORY_MIB` 报告。两项都在下次启动会话时生效。

「音频」默认关闭。开启后 worker 在会话启动时挂载 Virtio Sound 设备，Wine 才能枚举声卡并输出声音；关闭时不挂载该设备，guest 没有声卡，宿主也不打开音频流。该开关在下次启动会话时生效。

WineTong 会话按桌面容器的实测像素尺寸计算横向虚拟桌面。高分辨率模式使用完整尺寸；默认低分辨率模式取宽高各一半。长边作为宽度，短边作为高度；正方形容器采用 4:3，长边超过 4096 像素时按比例缩小；未取得测量值时使用 640×480。旋转和分屏时，XComponent 在新容器里按当前 Wine 会话的比例居中显示。窗口尺寸只影响宿主呈现和下次 Wine 启动，当前打开的程序继续在原会话中运行。

## 会话与 HostFS

`wine-session` 以独立用户创建 prefix，初始化 `wineboot`，设置 DPI、光标和 EmulateModeset，然后启动 `explorer /desktop=shell`。Explorer 的命令行目标是 `C:\ProgramData\WineTong\keep-alive.exe`：桌面只在保活程序存续期间存在，会话退出取决于 weston 和保活程序的生命周期，不取决于任何被启动的应用。保活程序和诊断探针都放在 C 盘，避免 `Z:` 被下载授权重映射后锚点失效。

目标程序由控制服务独立 `wine <目标>` 启动，`waitpid` 记录真实 pid 和退出码。独立进程要落到 `shell` 桌面，需要 `HKCU\Software\Wine\Explorer\Desktop=shell`。该值只在 explorer 建立桌面窗口之后写入；每次启动前从 `user.reg` 清掉上一会话的残留，否则启动早期的 Wine 进程会先创建同名桌面，explorer 的 `CreateDesktopW` 失败，整个会话结束。

HostFS 产品的 C 盘映射到 WineTong 的 `files/drive_c`。Z 盘经系统下载选择器授权，映射到 `Download/app.hackeris.winetong/`。Wine 的 unixfs 命名空间（Explorer 里的 `/` 入口）在每次启动时从注册表移除，默认指向 `/` 的 `Z:` 映射也会被重写，因此 Explorer 只显示 C: 和授权后的 Z:。worker 是进程内线程，拿不到 ArkTS 文件访问框架的挂载视图，因此 ArkTS 侧先 `fs.open(URI)` 取得目录 fd，再以 `fd:<n>` 交接给 `start()`；worker 不打开路径。授权 URI 经 preferences 持久化，后续会话静默恢复；覆盖安装后通常保留该授权，个别环境会重新确认一次。判断启动回归时先区分装后首启与热启动。

guest 将 HostFS 槽位 0、1 分别映射为 C: 和 Z:，然后运行原版 `wineboot`。诊断构建在 C、Z 中各写一份测试文本，Wine 的 `cmd` 读取并写回；两份内容都匹配时记录 `HOSTFS_HAP_ROUNDTRIP c=1 z=1`。 [HarmonyOS 下载目录 API](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/save-user-file/)

## 产品构建

手机全新安装和任务栏恢复回归使用的 1.0.5 gadget 版本见[构建输入和回归范围](repro/README.md)。

标准入口是 `winetong/scripts/build-product.sh`：从仓库 HEAD 完成 stage、ohpm 安装、调试签名构建和包断言，成功后把签名 HAP 覆盖写到 `.build/winetong/product-hap/entry-default-signed.hap`，并删除 stage 目录；失败时保留 stage 并以非零退出码退出。

```bash
bash winetong/scripts/build-product.sh "$work/kernel/vmlinux" \
  "$work/worker-product/worker/libuml_shell_worker.so" "$work/product-media" \
  "$signing_config"
```

位置参数对齐 `stage.sh`：VMLINUX、WORKER_SO、MEDIA_DIR、SIGNING_JSON。第 4 个参数可省略，用 `WINETONG_SIGNING_JSON` 传入。stage 写构建清单 `winetong-build.json`（stage 根目录和 HAP rawfile 各一份，包断言核对一致）：`engine` 取自 worker 扫描，`ubuntu_series` 取自 `packages.tsv`，`media_sha256_16` 取自盘镜像 SHA256SUMS，`worker` 取 worker 输入目录名。About 页只显示 Wine 版本和 Weston/XWayland 显示栈，不展示这份清单。

环境变量：`READELF`（非 x86_64 构建机传 NDK 的 `llvm-readelf`）、`HVIGORW` 或 PATH 上的 `ohpm`/`hvigorw`/`node`，`DEVECO_SDK_HOME` 原样透传。`WINETONG_DESKTOP_PROBE=1` 构建诊断探针包；`WINETONG_D3D_RENDERERS` 开放 WineD3D 渲染档；`WINETONG_DXVK_RELEASE_DIR`、`WINETONG_VENUS_ICD_DIR` 装配 DXVK 介质。`WINETONG_REQUIRE_DXVK` 默认为 1，产品 HAP 缺少 DXVK profile 时构包失败；只有显式的 WineD3D 诊断包才传 0。App 源码默认取自 Git HEAD，未提交的 ArkTS 改动不会进入 HAP；`WINETONG_STAGE_SOURCE=tree` 改取工作树，只用于未提交改动的真机测试，产品构建不用。

### GPU 与 DXVK 验证介质

试验 worker 在 WineTong worker 参数上追加 `UML_OHOS_VIRTIO_VIRGL_PREFIX`（取 `$work/graphics/prefix`）、`UML_OHOS_VIRTIO_VENUS=ON` 和 `UML_OHOS_VENUS_NATIVE_BUFFER_IMAGE=ON`。renderer prefix 用[共享图形栈构建入口](../runtime/display/virgl-deps/build-virgl-deps.sh)生成。Venus 构建必须同时给 `--vrend-chain`：OHOS 的 in-process 补丁按 Kernarium 的 vrend 系列生成，不带链的源码树打不上。

```bash
bash runtime/display/virgl-deps/build-virgl-deps.sh --venus --vrend-chain "$kernarium" \
  "$ndk" "$work/graphics"
```

`--vrend-chain` 指向构建段准备的固定 Kernarium checkout。脚本按该 checkout 的系列清单逐个应用上游补丁并核对数量，再应用两个移植补丁和 OHOS 的 in-process、Venus 补丁，任何一步失败则构建失败。验收方式：删除 `$work/graphics` 后从零重跑本段，用新 prefix 构建 worker、装配产品 HAP，在 Pad 上复测主菜单来回切换。Weston 默认 Pixman；传 `WINETONG_VENUS_ICD_DIR` 后 `stage-product-media.sh` 装入同版本 Ubuntu 的 `libvulkan_virtio.so` 和 `virtio_icd.json`，并把 Weston 切到 GL。

离屏探针复用仓库的 Virgl 和 Venus 用例。AMD64 交叉构建需要 sysroot 中的 Ubuntu `libc6-dev`、`linux-libc-dev`、目标 ELF 库以及 libdrm、GBM、EGL、GLES、Vulkan 的 C 头。目标 ELF 库取自同一份 WineTong rootfs，链接器和编译器可使用 OHOS NDK 的 Clang/LLD。

```bash
UML_VENUS_CC="$ndk/llvm/bin/clang" \
  bash graphics/guest/venus/tests/build-gpu-smoke-amd64.sh "$sysroot" "$virgl_source/src" "$probes"
bash winetong/tests/stage-gpu-smoke-media.sh "$product_media" "$kernel/usr/gen_init_cpio" \
  "$probes" "$smoke_media"
```

`--x11-windows` 验证 XWayland：在 `$probes` 中放入 Ubuntu 26.04 的 `mesa-utils-bin`（`glxinfo`、`glxgears`）和 `vulkan-tools`（`vkcube`），离屏探针结束后启动桌面，查询 X11 扩展并逐个启动 GLX 与 Vulkan XCB 窗口，宿主抓图并以同一 App PID 的 `WineTongGpuTest` 和 `UMLVirglScanout` 核对结果。`--wine-windows` 或 `--wine-pe32` 验证 Windows PE32+/PE32：用 LLVM MinGW 编译 `opengl32.dll`/`vulkan-1.dll` 探针，临时复制到现有 C 盘，沿用当前 prefix 和虚拟桌面，测试后移除。

DXVK 候选介质把 `WINETONG_DXVK_RELEASE_DIR` 指向已解包的官方 DXVK 2.6.2，`WINETONG_DXVK_LICENSE` 指向 v2.6.2 源码的 LICENSE，`WINETONG_VENUS_ICD_DIR` 指向按 [Venus 构建入口](../graphics/guest/venus/build.sh)生成的候选 ICD。介质装配和 HAP 检查都核对 32/64 位 DLL 的 [锁定哈希](graphics/dxvk/release-2.6.2.sha256)。

应用库的「启动设置」可为 32 位和 64 位 EXE 选择「DXVK · Vulkan」。guest 把两组 DLL 装入 WoW64 的 `system32`/`syswow64`；切回常规介质时，按发布哈希识别自己安装的 DLL 并换回 Wine 内置 DLL。 [DXVK 2.6.2 官方安装说明](https://github.com/doitsujin/dxvk/blob/v2.6.2/README.md#how-to-use)

产品默认构建携带 DXVK profile：介质包含官方 DXVK 2.6.2 的两套 DLL 和兼容 Venus ICD，HAP rawfile 写 `winetong-dxvk-release.txt`。构建机生成的 HAP 必须通过 `WINETONG_REQUIRE_DXVK=1` 的 profile 断言。

宿主 virglrenderer 必须应用 `runtime/display/virgl-deps/virglrenderer-venus-xfb-stream-zero.patch`。DXVK 2.6.2 固定请求 `transformFeedback=1`、`geometryStreams=1`，Maleoon 920 原生报告 `geometryStreams=0`；缺补丁时 `vkCreateDevice` 返回 `VK_ERROR_FEATURE_NOT_PRESENT`，表现为 D3D11 设备创建失败。worker 必须链接带该补丁的前缀。

相干缓冲只有以 `GL_AMD_pinned_memory` 钉住的宿主页才能导出给 guest，所以 `virglrenderer-vrend-buffer-storage-needs-pinned-memory.patch` 让 `VIRGL_CAP_ARB_BUFFER_STORAGE` 跟随该扩展。宿主 GL 是 Zink 而 Vulkan 驱动没有 `VK_EXT_external_memory_host` 时（MateBook 的 MOR-M1），缺少这个补丁会在 Xwayland 的 `glMapBufferRange` 报 `GL_OUT_OF_MEMORY` 并中止，wineboot 随即以 `kernel32.dll status c0000135` 失败。启动日志 `UMLVirgl host_gl ... pinned_memory=` 是 WARN 级，发布机可见。

应用设置新增「默认 Direct3D 引擎」：自动、WineD3D OpenGL、WineD3D Vulkan、DXVK Vulkan。自动在介质报告 DXVK 时优先 DXVK，否则沿用介质默认；WineD3D 档位只在介质开放对应渲染档时出现。单个程序的「启动设置」仍可覆盖全局默认。

### Direct3D 能力与限制

当前验收固定 WineHQ Wine 11.0、官方 DXVK 2.6.2 和 Maleoon 920 的 Venus ICD。DXVK 3.x 和 D3D11.1 不在本轮范围。下表中的设备证据多数来自 Wine 10.0 媒体；Wine 11.0 媒体已切换，D3D 矩阵待真机复验。

| 目标 | 当前状态 | 主要限制 |
| --- | --- | --- |
| D3D9 | 官方 DLL 配合候选 Venus，在 gadget 和 FEX 上通过 x86、x64 的纹理回读、120 帧矩阵和 Tropics。 | 宿主无 `multiViewport` 和 `textureCompressionBC`。单视口在驱动侧处理；BC 纹理由 GPU 计算解码，覆盖 DXT1–5、ATI1/ATI2 和更新路径。 |
| D3D10.0/10.1 | 两种功能级别通过设备创建、绘制、双源混合和流输出。 | 2.6.2 的设备请求还要求 `dualSrcBlend`、`transformFeedback` 和 `geometryStreams`，由 Venus 按实际能力补齐。 |
| D3D11.0 | 通过间接绘制、间接计算、三类细分、双流捕获、结构化 UAV 和代表性 typed UAV。产品报告 `pipelineStatisticsQuery=0`。 | 流水线统计只在诊断路径启用；typed UAV 跨阶段组合、SO 与统计同一绘制仍待验收。 |
| D3D11.1 | 诊断驱动在两种位宽取得 `b100`，覆盖逻辑运算和顶点 UAV 原子操作。 | 默认不启用，按后续需求单独验收。 |

WineD3D 的 Vulkan 读回在 sRGB 路径返回黑色（Wine 10 记录），DXVK 正常。DXVK 需要 `multiViewport` 和 `textureCompressionBC`，驱动层已提供诊断实现；发行版 Venus 直接创建 D3D9 设备仍失败。

## 构建

先按维护指南准备固定 Kernarium checkout 和 arm64 Linux 基线。以下命令在仓库根目录运行。用本机 OHOS NDK 路径赋值 `ndk`，并准备固定 FEX checkout。FEX 提交来自 Kernarium 的 `dependencies/manifest.tsv`，用于编译 SoftFloat 和 Cephes。

```bash
work="$PWD/.build/winetong"
kernel_work="$PWD/.build/kernel/mainline-6.18/$(cat kernel/mainline-6.18/kernarium.rev)"
mkdir -p "$work"
bash kernel/mainline-6.18/prepare-x86-source.sh "$kernarium" "$kernel_work/linux" "$work/linux"
bash kernel/mainline-6.18/build-disk-kernel.sh "$work/linux" "$ndk" "$work/kernel" winetong/kernel/desktop.tsv
bash runtime/kernarium/build-network-deps.sh "$kernarium" "$ndk" "$work/network"
bash runtime/kernarium/build-x86-math.sh "$kernarium" "$fex" "$ndk" "$work/inputs/math"
bash runtime/display/virgl-deps/build-virgl-deps.sh --venus --vrend-chain "$kernarium" \
  "$ndk" "$work/graphics"
bash winetong/scripts/build-worker.sh "$kernarium" "$ndk" "$work/worker-product" \
  "$work/kernel/vmlinux.contract" "$work/graphics/prefix" "$work/network/prefix" \
  "$work/inputs/math/prefix" gadget
```

内核 profile 带 `network` 能力，worker 链接静态 SLiRP。guest 内核按 `ip=dhcp` 配置 `eth0`，init 把 SLiRP 的 DNS 代理写入 `/etc/resolv.conf`。

FEX 组合把最后的 `gadget` 换成 `fex --fex-root="$work/inputs/fex"`，FEX root 来自 `build-x86-fex.sh` 的该输出目录。产品 worker 通过 `winetong/scripts/build-worker.sh` 调用共享入口 `runtime/worker/build-worker.sh`；入口从 `$work/kernel/vmlinux.contract` 读取 system、network、hostfs 和 smp 能力，产品包装声明 Virtio 输入、vsock、Venus、NativeBuffer 图像能力和两核构建默认值。产品内核用 `winetong/kernel/desktop.tsv`。

### 输入布局

外部输入固定在 `.build/winetong/inputs/`：

| 目录 | 内容 |
| --- | --- |
| `dxvk-2.6.2/` | 官方 DXVK 2.6.2 的 `x32/`、`x64/`、`LICENSE` |
| `venus-icd/` | `libvulkan_virtio.so`、`virtio_icd.json` 和许可文件 |
| `wine-addons/` | Gecko 和 Mono MSI 及固定的 `SHA256SUMS` |
| `cursor/cursors/` | Xcursor 主题的 `cursors/` |
| `keep-alive/keep-alive.exe` | 会话保活程序（PE32+ x86-64） |
| `fex/` | `build-x86-fex.sh` 输出 |
| `math/prefix/` | `build-x86-math.sh` 输出 |
| `venus-sysroot/` | 构建 Venus ICD 用的 Ubuntu amd64 开发 sysroot |

已有验证过的介质、FEX root 和 math 前缀时，用一次收集命令生成这份布局并核对 DXVK、MSI、PE 头和 ELF 架构：

```bash
bash winetong/scripts/prepare-inputs.sh \
  --media "$work/product-media" --fex "$work/fex-source" \
  --math "$work/math-source/prefix" "$work/inputs"
```

之后各构建入口直接写入这个布局：`build-x86-fex.sh` 输出到 `$work/inputs/fex`，`build-x86-math.sh` 输出到 `$work/inputs/math`，`fetch-wine-addons.sh` 输出到 `$work/inputs/wine-addons`，保活程序放在 `$work/inputs/keep-alive/`，Venus ICD 构建放在 `$work/inputs/venus-icd/`，DXVK 官方包解压到 `$work/inputs/dxvk-2.6.2/`。介质装配使用这些固定变量：

```bash
WINETONG_KEEPALIVE_EXE="$work/inputs/keep-alive/keep-alive.exe"
WINETONG_VENUS_ICD_DIR="$work/inputs/venus-icd"
WINETONG_DXVK_RELEASE_DIR="$work/inputs/dxvk-2.6.2"
WINETONG_DXVK_LICENSE="$work/inputs/dxvk-2.6.2/LICENSE"
WINETONG_WINE_ADDONS_DIR="$work/inputs/wine-addons"
WINETONG_CURSOR_THEME_DIR="$work/inputs/cursor/cursors"
```

### guest 媒体

使用官方 `ubuntu-base-26.04.1-base-amd64.tar.gz`。构建脚本核对基底 SHA-256，由 APT 从清华镜像验证 Ubuntu 仓库签名，WineHQ 仓库的签名密钥按 SHA-256 固定。`guest/packages.txt` 固定 Wine 包版本。镜像构建在独立的挂载和 PID 命名空间内运行 apt 和 dpkg，写出实际包版本、介质 SHA-256 和 GPT 分区表。amd64 构建机默认使用 `chroot`。 [Ubuntu Base 校验清单](https://cdimage.ubuntu.com/ubuntu-base/releases/26.04/release/SHA256SUMS) · [WineHQ Resolute 软件包](https://dl.winehq.org/wine-builds/ubuntu/dists/resolute/main/binary-amd64/Packages.gz)

WineHQ 的 amd64 `wine-stable` 包自带 WoW64，`/usr/bin/wine` 始终选择 wine64，产品不创建 `WINEARCH=win32` 前缀。介质因此不安装 `wine32:i386`，apt 源与 `dpkg --add-architecture i386` 一并移除。

Wine 的影音播放使用 amd64 GStreamer。`guest/packages.txt` 安装 `gstreamer1.0-plugins-base`、`gstreamer1.0-plugins-good` 和 `gstreamer1.0-libav`，供 Wine 的 32 位和 64 位应用使用。产品镜像裁剪保留这些插件的依赖，并检查 `decodebin` 所在的播放插件、AVI 解封装、JPEG 和 libav 插件的 ELF 依赖。

guest 内容变更优先走增量构建，以最近一次媒体产物的 `rootfs/` 为基线：

```bash
WINETONG_KEEPALIVE_EXE="$work/keep-alive.exe" \
bash winetong/guest/build-rootfs.sh --from "$work/media" "$work/media-next"
```

全量路径用于首次构建、减包或基础系统变更：

```bash
WINETONG_KEEPALIVE_EXE="$work/keep-alive.exe" \
bash winetong/guest/build-rootfs.sh "$ubuntu_base_amd64" "$work/media"
READELF="$ndk/llvm/bin/llvm-readelf" bash winetong/scripts/stage.sh "$work/stage" \
  "$work/kernel/vmlinux" "$work/worker/libuml_shell_worker.so" "$work/media"
```

两条路径都把 init、`winetong-session`、`weston.ini`、可选探针和静态设备节点装进 `rootfs/`，再由 `scripts/pack-rootfs.sh` 打成单分区 GPT 盘，写出只含磁盘条目的 `SHA256SUMS` 和 `partition-table.json`。增量输入只需要基线媒体的 `rootfs/`、`packages.tsv` 和磁盘校验值，不依赖 initramfs。

`WINETONG_KEEPALIVE_EXE` 指向会话保活程序的 PE32+ 文件。产品媒体必须提供，`stage-product-media.sh` 拒绝缺少保活的输入媒体。保活程序由下面的脚本构建，GUI 子系统，不创建窗口：

```bash
bash winetong/guest/build-keep-alive.sh "$work/keep-alive.exe"
```

系统输入法使用镜像内的 XIM 服务。保活程序将可编辑的 Win32 Edit、RichEdit 焦点传给服务，服务再通过 Virtio-vsock 推送给 HAP。启用自动弹出时，用当前源码重建保活程序并通过 `WINETONG_KEEPALIVE_EXE` 装入镜像。

增量路径复制基线 rootfs 后只补装缺失包，验收断言与全量一致，并在 `incremental-from` 记录基线出处。媒体清理政策：只保留最新媒体的 `rootfs/` 作为增量基线。

ARM64 构建机可通过 `WINETONG_AMD64_RUNNER` 指定 `<rootfs> <program> [args...]` 包装脚本。已验证 PRoot 5.5.0 配合 QEMU 7.2 的 `qemu-x86_64-static` 可以安装本地 `.deb` 并执行 `postinst`。构建 PRoot 前应用 `winetong/guest/proot-arm64-faccessat2.patch`，使构建时的 APT 能读取 Ubuntu 签名公钥。

```bash
#!/usr/bin/env bash
set -euo pipefail
rootfs=$1
shift
exec /path/to/proot -r "$rootfs" -q /path/to/qemu-x86_64-static -w / "$@"
```

guest 磁盘逻辑容量为 6 GiB，由 `guest/disk-size-mib` 同时提供给镜像构建和 worker。worker 把镜像展开为稀疏文件，为 Wine 首次复制两种位宽的 DLL 及后续应用数据留出空间。当前私有根盘名为 `winetong-ubuntu-26.04-wine11-direct-amd64.img`。引擎重启时复用该磁盘，worker 校验主备 GPT 后启动同一份根文件系统。镜像装配检查 Weston、XWayland 和 seatd 的包清单，并拒绝装有独立 Xorg 服务端的镜像。

### HAP 装配与诊断探针

`stage-product-media.sh` 在已有媒体上更新磁盘 rootfs，装入当前 guest init、`wine-session`、`weston.ini`、静态 x86-64 控制服务和关机助手、光标主题、Wine Gecko/Mono add-on 和可选 DXVK/Venus 载荷，然后重新打包磁盘。

```bash
bash winetong/guest/fetch-wine-addons.sh "$work/wine-addons"
WINETONG_WINE_STRIP="$ndk/llvm/bin/llvm-strip" \
WINETONG_WINE_READELF="$ndk/llvm/bin/llvm-readelf" \
WINETONG_WINE_ADDONS_DIR="$work/wine-addons" \
WINETONG_CURSOR_THEME_DIR="<Xcursor theme>/cursors" \
bash winetong/scripts/stage-product-media.sh "$work/media" "$work/product-media"
```

`fetch-wine-addons.sh` 下载 Wine 11.0 请求的 add-on：wine-gecko 2.47.4 的 x86 和 x86_64 两个 MSI、wine-mono 10.4.1 的 x86 MSI。版本、文件名和 SHA-256 固定取自 Wine 11.0 的 `dlls/appwiz.cpl/addons.c`，与 guest 内 `appwiz.cpl` 编译的请求名一致。stage 把它们装进 `/usr/share/wine/{gecko,mono}/`；Wine 在程序首次需要 .NET 或内嵌 HTML 时从本地 MSI 静默安装到 prefix，离线可用，不再弹出 Wine Gecko Installer 下载对话框。首次创建 prefix 的 `wineboot --init` 只对这一条命令设置 `WINEDLLOVERRIDES=mscoree=d`：wineboot 注册 mscoree 时会顺带安装 mono MSI（实测在 `drive_c/windows/mono` 写出约 230 MB），禁用一条进程即把 mono 安装移出首启；fake-DLL 注册仍由 wine.inf 完成。wine-session 在 `C:\ProgramData\WineTong\addons\` 生成 `install-mono.bat` 和 `install-gecko.bat`，设置页按需启动；脚本通过 `\\?\unix` 路径调用本地 msiexec，并写 `mono.ok`/`gecko.ok` 或对应的 `.failed` 供 App 读取安装结果。stage 在 trim 之后再次校验三个文件，缺失或被替换时构包失败。三个 MSI 合计 194.6 MB，介质基本按原大小增长：rootfs 从 1159 MiB 增至 1344 MiB，磁盘镜像从 365.8 MiB 增至 549.8 MiB，产品 HAP 从 392.4 MiB 增至 576.3 MiB。

打包前 `guest/trim-product-rootfs.sh` 收缩产品 rootfs：删除 `/opt/wine-stable` 下的 `.a` 导入库（guest 不编译 Windows 程序）；剥离 PE builtin 的 DWARF 调试段，导出表、段表和重定位不动，Wine 运行时不读调试段；删除运行时不可达的 Ubuntu 包文件，包括 apt/gpgv/ubuntu-keyring、iso-codes 和 Weston 的 RDP/VNC/remoting 依赖栈及其独占依赖。Wine 可选组件（sane、gphoto2、ALSA 插件）及其依赖闭包保留。该步骤断言 PE 无 `.debug_` 段、无 `.a`，并用 `readelf` 校验 weston、Xwayland、seatd、`systemd-udevd`、`udevadm`、wine 及其 x86_64-unix 模块的 `DT_NEEDED` 闭包全部能在 rootfs 内解析。dpkg 数据库和 `packages.tsv` 不随文件删除更新：产品 rootfs 是运行镜像，guest 不运行包管理器。功能损失限于 `rdp-backend`/`vnc-backend` 和 guest 内的 apt。重建实测（同一份不含 add-on 的介质）：rootfs 从 2214 MiB 降到 1159 MiB，磁盘镜像从 705.6 MiB 降到 365.8 MiB，产品 HAP 从 732.2 MiB 降到 392.4 MiB，减少 46.4%。Pad 全新安装首启约 4 分钟到桌面；记事本、D3D11 探针（Venus、feature level 11_0、0 失败）和红警 2 主菜单及单人菜单渲染正常。

`winetong_ctl` 由当前源码编译，媒体装配核对二进制内的 `WINETONG_CTL_ABI_MARKER`；进程列表、结束任务和会话退出后的重启都在设备上验收。诊断探针包用 `WINETONG_DESKTOP_PROBE=1` 构建，媒体构建时把两个探针和 `enabled=1` 装进磁盘 rootfs；探针复制到 `C:\ProgramData\WineTong\probe\`，PE32+ 探针作为 explorer 锚点，标记写在上一级目录。

## 验收

### Weston 与 XWayland

产品媒体默认 Weston Pixman，XWayland 软件绘制。GPU 介质把 Weston 切到 GL 并装入 Venus ICD。验收检查 renderer、DRI3/Present、`glxinfo`、`vkcube`、窗口呈现、fence 和像素。XWayland 访问 render node 需要 `render` 组，构建种子和已有 guest 盘启动时补齐该附加组。

原生 Wayland 的局部更新与 Wine 窗口遮挡对照见[拖窗黑块和残影定位](../docs/winetong-repaint.md)。拖窗黑块的来源是 X server 对暴露区域执行背景填充：Wine 窗口的 X 背景为黑色，虚拟桌面没有 X 背景，因此重叠窗口露出时先显示黑块或旧像素，随后由应用重绘。Wine 10 和 11 都会出现。对虚拟桌面的直接子窗口开启 X Composite 自动重定向可保留被遮挡内容；为桌面设置实测背景色可清除旧像素。

### PE32 与 WoW64

产品不创建 win32 prefix。PE32 程序通过 Wine 的 experimental wow64 模式运行，Unix 侧使用 amd64 图形库。`WINETONG_DESKTOP_PROBE=1` 的媒体会输出 `WINETONG_PE32PLUS_PE32_IO_OK`，两个探针窗口显示 `Saved`。发行版 Wine 的 D3D9 创建设备仍要求多视口和 BC 纹理，DXVK 需要用候选 Venus 的驱动侧实现。

## 已知问题

- 拖窗黑块和残影由 X11 暴露处理产生，Wine 10 和 11 都有。根因和对照方法见[拖窗黑块和残影定位](../docs/winetong-repaint.md)。产品侧尚未启用 X Composite 自动重定向和桌面背景回填。
- FEX 的 D3D9/D3D11 全屏交换链在部分截图里保留约 10% 的上一阶段颜色。guest X11 窗口已带有旧像素，具体漏画点未确认，登记为延期的全屏画质问题。
- WineD3D 的 Vulkan 读回在 sRGB 路径返回黑色；DXVK 2.6.2 正常。该项在 Wine 10 上定位，Wine 11 媒体待复验。
- D3D11 流水线统计默认关闭。查询实现和部分组合已有诊断证据，产品报告 `pipelineStatisticsQuery=0`。
- 正式发布签名和发布 Profile 的 ACL 行为未验证。
- 启动瞬间的引擎日志可能被 hilog 按进程流控丢弃，排查前执行 `hilog -Q pidoff`。
- 低分辨率模式已避免固定像素字体过小：记事本的编辑文字与菜单协调。开启高分辨率模式后，声明 `dpiAware` 且使用固定像素字体的程序仍会出现编辑文字小于菜单和默认控件。Wine 内置记事本是代表：默认编辑字体硬编码为 `-12` 像素的 `System` 位图字体（192 DPI 下实际 16 px），而默认 GUI 字体为 27 px；winecfg、regedit 等使用默认控件的程序显示正常。Wine 会读取 `HKCU\Software\Microsoft\Windows NT\CurrentVersion\AppCompatFlags\Layers`，按小写 EXE 文件名或默认值应用 `DPIUNAWARE`，强制该程序走 DPI 虚拟化并整体放大。
