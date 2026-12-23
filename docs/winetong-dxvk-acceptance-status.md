# WineTong D3D9、D3D10 和 D3D11 验收状态

## 验收对象

产品功能级别为 D3D9、D3D10.0、D3D10.1 和 D3D11.0，使用官方 DXVK 2.6.2、候选 Venus ICD 和 Gadget、FEX 两种引擎，Windows 程序覆盖 x86、x64。当前 guest 镜像已切换到 WineHQ Wine 11.0；Wine 11.0 已在 Pad 验证桌面和 PE32 启动，下列 D3D 设备证据来自 Wine 10.0 媒体，D3D 矩阵待复验。 [共享 Venus](../graphics/guest/venus/README.md) · [适配方案](winetong-vulkan-compatibility.md)

## 已通过

| 项目 | 状态 |
| --- | --- |
| 持续呈现、窗口和全屏 | 两种引擎各通过 x86、x64 的 D3D9、D3D10.0、D3D10.1、D3D11.0，每组持续约 32 秒，窗口、调整尺寸、全屏和恢复阶段通过像素与退出状态校验。 |
| D3D10.1、D3D11.0 MSAA 统计 | 两种引擎各通过四组 Venus 硬件用例。 |
| 262144 实例的普通 Count | 两种引擎通过非索引 16 批和索引 8 批，应用片元数、末实例、像素和可用位通过。 |
| 普通及细分 Count 与遮挡查询共存 | 两种引擎的索引和非索引用例通过。 |
| 合编候选的常规渲染抽查 | 两种引擎的 D3D9、D3D10.1、D3D11.0 产品入口通过，常规日志报告 `pipelineStatisticsQuery=0`。 |

常规介质中 8 个产品 DLL 与 DXVK 2.6.2 锁定清单一致，Venus ICD 与合编产物一致。签名 HAP 通过验签、覆盖安装和启动检查。

## Wine 11 复验进展

2026-11-28：在 Wine 11.0 + Venus 产品介质上补齐宿主 virglrenderer 的 `geometryStreams` 零号流适配后，官方 DXVK 2.6.2 的 D3D11.0 和 D3D10.1 设备创建通过（`requested=b000 actual=b000 hr=00000000`，`requested=a100 actual=a100 hr=00`）。D3D9、D3D10.0、持续呈现、MSAA 和查询项仍待按原矩阵复验。

## 未完成

- 除数为 1 的索引逐实例顶点输入：两种引擎的硬件用例均读到应用片元数 `40,20`，软件参考为 `40,28`；末实例计数一致，缺少的片元发生在末实例之外，根因待分析。除数为 0 或大于 1 的代码保留在独立工作树。
- 超容量绘制回退时仍有部分统计结果无法完成。默认公开 `pipelineStatisticsQuery` 的条件尚未满足。
- 队列和 MSAA 的 lavapipe 软件对照仍有失败；对应的 Venus 硬件结果按用例记录。
- FEX 的 D3D10.1/D3D11.0 全屏截图保留约 8.9% 的上一阶段橙色残留。该项已延期，实拍和阶段保留供后续定位。
- 合编候选的无诊断 HAP 单独重装复验延期。

## 共享驱动迁移

默认、队列诊断和细分实验三套配置已用相同归档和工具链重放，迁移前后源码树、顶点诊断着色器头文件一致，重建的 ICD、JSON 和许可与 Pad 候选一致。重新装配的常规、诊断和帧时间介质中，49 个 initramfs 条目逐项核对，唯一字节差异是新编译 `winetong-task.exe` 的 PE 时间戳。

构建机的 lavapipe 默认启动时，LLVM ORC 无法从进程全局符号范围解析 `llvm_orc_registerEHFrameSectionWrapper`。给测试进程预加载系统 LLVM 17 库后，软件 Vulkan 细分回归六组通过。 [构建机复现命令](../graphics/guest/venus/README.md#openeuler-arm64-构建机的软件对照)
