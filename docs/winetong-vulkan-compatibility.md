# WineTong 的 D3D9、D3D10 和 D3D11 适配方案

## 目标与范围

目标是在 WineTong 的 x86 和 x64 应用中使用上游 DXVK，通过 UML 的 Vulkan 图形驱动在 Maleoon 上运行。验收按 D3D9、D3D10.0/10.1、D3D11.0 组织，固定 WineHQ Wine 11.0 和官方 DXVK 2.6.2。DXVK 3.x 只用于调查上游版本差异；D3D11.1 保留诊断能力，不在本轮产品范围。

工作落在 guest 的 Vulkan 用户态。BCn 复用现有 Vulkan 层，命令和着色器转换以 Mesa Venus 的 Vulkan 对象状态为主。先用原生 Vulkan 探针或实验层验证算法，产品实现的位置由语义覆盖、缓存和对象生命周期、提交开销决定。DXVK、Wine 的 Vulkan 应用与 guest 原生 Vulkan 应用共享通过验收的能力。 [Mesa Venus 驱动](https://docs.mesa3d.org/drivers/venus.html)

| 层 | 负责的工作 | 实现入口 |
| --- | --- | --- |
| WineTong 与 Wine | 按 Wine 标准 WoW64 目录安装上游 DLL，按应用选择 WineD3D 或 DXVK，分别测试 `system32` 与 `syswow64`。 | `winetong/guest` 和 `winetong/scripts/stage-product-media.sh`。 |
| UML guest Vulkan 驱动 | 统一查询结果与实际功能，维护虚拟资源、管线状态、着色器改写与命令转换。 | 锁定的同版 Ubuntu Mesa Venus 和 [BCn 层构建入口](../winetong/tests/build-d3d9-bcn-layer.sh)。 |
| UML Virtio GPU 与宿主 Venus | 提交实际可用的 Vulkan 命令，负责资源映射、同步和呈现。原生 Vulkan 也复现的偏差，在宿主 shader 翻译或驱动工作绕过处验证修正。 | [Virtio GPU 实现](../runtime/virtio/gpu_virgl.cpp)和[宿主 renderer 构建入口](../runtime/display/virgl-deps/build-virgl-deps.sh)。 |
| HarmonyOS Maleoon | 提供原生 Vulkan 特性与限制，作为硬件直通和等价转换的依据。 | [宿主原生 GPU 探针记录](android-gpu-port.md)。 |

## 当前能力

设备证据多数来自 Ubuntu Wine 10.0 媒体。Wine 11.0 媒体已切换，D3D 矩阵待真机复验。

| 目标 | 当前状态 | 主要限制 |
| --- | --- | --- |
| D3D9 | 官方 DLL 配合候选 Venus，在 gadget 和 FEX 上通过 x86、x64 的纹理回读、120 帧矩阵和 Tropics。 | 宿主无 `multiViewport`、`textureCompressionBC`。单视口在驱动侧处理；BC1–BC7 由 GPU 计算解码，覆盖 DXT1–5、ATI1/ATI2 和 `UpdateSurface`。发行版 Venus 直接创建 D3D9 设备仍失败。 |
| D3D10.0/10.1 | 两种功能级别通过设备创建、绘制、双源混合和单流输出。D3D10 查询按 2.6.2 的 88 字节结果处理，64 字节请求返回 `E_INVALIDARG`。 | 2.6.2 的设备请求还要求 `dualSrcBlend`、`transformFeedback` 和 `geometryStreams`，由 Venus 按实际能力补齐。双源减法、反向减法和多采样组合按实际路径单独验收。 |
| D3D11.0 | 通过间接绘制、间接计算、三类细分、双流捕获、结构化 UAV 和代表性 typed UAV。产品报告 `pipelineStatisticsQuery=0`。 | 流水线统计只在诊断路径启用；typed UAV 跨阶段组合、SO 与统计同一绘制、部分间接绘制批次仍待验收。 |
| D3D11.1 | 诊断驱动在两种位宽取得 `b100`，覆盖逻辑运算和顶点 UAV 原子操作。 | 默认不启用，按后续需求单独验收。 |

Venus 和宿主 Maleoon 920 都报告 `multiViewport=0`、`maxViewports=1`、`textureCompressionBC=0`，并缺少 `dualSrcBlend`、`geometryStreams`、`logicOp` 和 `vertexPipelineStoresAndAtomics`。`transformFeedback` 可用。DXVK 2.6.2 的 D3D9 设备创建把 `multiViewport` 和 `textureCompressionBC` 固定为 `VK_TRUE`；驱动侧为这两项提供诊断实现，产品验收仍以官方 DLL 的实际使用为准。

## 产品启动与测试介质

产品验收范围是 D3D9、D3D10.0/10.1 和 D3D11.0。用官方 DXVK 2.6.2，在代表性 Windows 程序中核对启动、持续渲染、窗口和全屏，以及退出后重开。

候选介质用 `stage-product-media.sh` 装配官方 DXVK 2.6.2 和通过当前差分验证的 Venus ICD：

```bash
WINETONG_WINE_STRIP="$ndk/llvm/bin/llvm-strip" \
WINETONG_WINE_READELF="$ndk/llvm/bin/llvm-readelf" \
WINETONG_DXVK_RELEASE_DIR="$dxvk" \
WINETONG_DXVK_LICENSE="$dxvk_license" \
WINETONG_VENUS_ICD_DIR="$venus_icd" \
bash winetong/scripts/stage-product-media.sh "$media" "$product_media"
```

装配在打包前调用 `guest/trim-product-rootfs.sh` 收缩 rootfs（Wine PE 调试段、`.a` 导入库和运行时不可达的包文件）。它保留 Wine 可选组件和验证所需的 DRM/GL 入口，删除 `rdp-backend`/`vnc-backend` 依赖栈和 guest 内的 apt。

磁盘的 rootfs 装配和 HAP 检查都核对 32/64 位 DLL 的 [锁定哈希](../winetong/graphics/dxvk/release-2.6.2.sha256)。应用库按程序选择 DXVK；32 位和 64 位 EXE 分别由 Wine 从 `syswow64` 和 `system32` 解析 DLL。切回常规介质时，guest 按发布哈希识别自己安装的 DXVK DLL 并换回 Wine 内置 DLL。 [DXVK 2.6.2 官方安装说明](https://github.com/doitsujin/dxvk/blob/v2.6.2/README.md#how-to-use)

D3D9 和流输出的诊断介质用 `tests/stage-d3d9-media.sh` 装配，相关输入包括 `WINETONG_D3D9_DXVK_DLL`、`WINETONG_D3D9_LVP_ROOT`、`WINETONG_D3D9_VK_FEATURE_PROBE`、`WINETONG_VK_STREAM_DIR` 和 `WINETONG_VK_VIEWPORT_DIR`。诊断载荷放在每次启动新建的 `/run/winetong-d3d9` tmpfs，避免旧诊断文件跨覆盖安装保留。

交换链和 Tropics 验收用 `winetong/tests/stage-tropics-media.sh` 装配。该脚本校验固定 MSI 和 8 个官方 DLL 的哈希，复用产品介质的 Wine、控制服务和 Vulkan ICD，通过与应用库相同的 Launch 实现启动程序，并在测试退出时清理临时文件。全屏退出后重开用 `WINETONG_TROPICS_FULLSCREEN_REOPEN=1`，按第 90、120、150 秒抓图核对实际模式、渲染器和进程退出状态。

## 实现约定

- 每项能力先用 Vulkan 用例证明等价，再更新设备特性、属性限制、格式查询与逻辑设备创建行为。驱动按已实现的语义和设备能力报告特性。
- 实验 Vulkan 层通过测试进程的层配置启用。Mesa 补丁和构建产物保持独立，走现有 `WINETONG_VENUS_ICD_DIR` 装配 `libvulkan_virtio.so` 和 ICD 清单。同一应用分别用基线介质和候选介质复验。
- 每项改动包含锁定的 upstream 版本与补丁、独立 Vulkan 用例、软件参考输出、Pad GPU 结果和官方 DXVK 前后的差分。先跑最小探针，再跑相关 Vulkan CTS 与 Wine Direct3D 回归。
- gadget 和 FEX 分别记录设备创建、像素/资源读回、窗口呈现、进程重启与版本切换。发布形态还需在对应的手机或 Pad 上验证。
- 记录帧耗时 p50/p95、GPU 临时资源峰值、重放或合并提交量，与同设备上一阶段对照。性能阈值随首次对照数据复核。
- 用标准 DLL 加驱动侧实现通过作为阶段完成条件。若差异是 DXVK 对该 D3D API 未实际使用的特性提出硬请求，另行准备可提交上游的通用修正和复现证据。

## 当前工作与已知缺口

流水线统计：DXVK 2.6.2 按驱动报告的 `pipelineStatisticsQuery` 启用设备特性，进入 GPU 查询路径后每个统计池请求 11 个字段。诊断 Venus 在活跃查询期间为普通 VS/FS 动态渲染选用重放管线，计算着色器每次执行原 VS 入口时增加计数；光栅通路提供片元计数和裁剪位置，未执行的细分、几何和计算阶段保留零值。产品启动的默认能力门保持关闭。剩余工作包括 typed 资源、跨阶段绑定、应用流输出与统计同一绘制、查询槽复用和命令缓冲重提。

双源混合：Maleoon 使用有序附件读取，Gadget 已通过 RGBA16F、RGBA32F、RGBA8 的加法和减法组合；四附件分通道路线的新增运算、多采样和剩余格式仍待验收。

D3D11.1：诊断路径覆盖逻辑运算和顶点 UAV 原子操作，更广的逻辑运算、复杂间接绘制、细分及几何阶段未覆盖，默认不启用。

已延期的问题：FEX 的 D3D9/D3D11 全屏交换链在部分截图里保留约 10% 的上一阶段颜色；guest X11 窗口已带有旧像素，具体漏画点未确认。DXVK 3.1.1 仍以 Vulkan 1.3 为基线，把 BC 压缩、多视口和双源混合列为通用硬要求，本阶段继续使用 2.6.2。
