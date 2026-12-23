# WineTong 图形栈性能探针

## 目的

在 guest 内跑一组固定的 D3D11 负载，把 DXVK 或 WineD3D 的 CPU 开销、Present 阻塞、逐 draw 成本和着色器首次使用成本分开记录。探针只输出原始样本，判定和表格由宿主脚本完成，改阈值不需要重跑设备。

## 组成

| 文件 | 作用 |
| --- | --- |
| `winetong/tests/gpu-stack-probe.c` | Windows 探针，输出 JSONL |
| `winetong/tests/build-gpu-stack-probe.sh` | 构建 x86_64、i686 探针和 DXVK prefix 助手 |
| `winetong/tests/gpu-stack-report.py` | 解析 JSONL，打印分位数、每 draw 成本和瓶颈标签 |
| `winetong/tests/run-gpu-stack-probe.sh` | 推探针到设备、等待结果、拉回并生成报告 |
| `winetong/tests/gpu-stack-dxvk.c` | 在 prefix 中安装或恢复 DXVK 2.6.2 的 DLL 对 |

## 负载

一轮按顺序执行：

- `clear-vsync0`、`clear-vsync1`：清屏 + Present，测 Present 的队列和垂直同步阻塞。
- `draws-1`、`draws-10`、`draws-100`、`draws-1000`：每帧 N 次 small triangle draw，斜率即每 draw 的 CPU 成本。
- `upload`：每帧上传 1920×1080 纹理并绘制，测上传路径。
- `compile-cold`、`compile-warm`：64 个不同像素着色器首次创建和复跑，测管线创建卡顿。

每帧记录：

- `frame_us`：Present 到 Present 的间隔。
- `draw_us`：Clear/Draw/UpdateSubresource 的 CPU 时间。
- `present_us`：`IDXGISwapChain::Present` 的 CPU 时间。
- `gpu_us`：`D3D11_QUERY_EVENT` 的完成延迟，环形查询保留 8 帧在途。
- `gpu_time_ms`：timestamp query 可用时记录整段（含预热）的 GPU 忙碌时间，由起始和结束两个 `D3D11_QUERY_TIMESTAMP` 相减得到；不可用时 `has_gpu_time=0`。

## 构建

工具链路径不进仓库。构建机放置 llvm-mingw 后：

```bash
TOOL=/path/to/llvm-mingw/bin
WINETONG_PE64_CC="$TOOL/x86_64-w64-mingw32-clang" \
WINETONG_PE32_CC="$TOOL/i686-w64-mingw32-clang" \
    bash winetong/tests/build-gpu-stack-probe.sh .build/winetong/gpu-stack-probe
```

产物：

- `gpu-stack-probe-x86_64.exe`
- `gpu-stack-probe-i686.exe`
- `gpu-stack-dxvk.exe`

## 运行

探针是控制台程序，带一个 640×400 的 D3D11 窗口。把 EXE 放到设备 Z: 盘，在应用的文件视图里点播放按钮，或在 Wine 桌面里双击。

```bash
HDC=/path/to/hdc bash winetong/tests/run-gpu-stack-probe.sh TARGET REMOTE_Z_DIR
```

脚本只负责推送和等待；启动仍由设备上的文件视图完成。结果文件名 `gpu-stack-<tag>-<arch>-<timestamp>.jsonl` 写在 EXE 同目录，最后一行是 `{"event":"done","failures":0}`。

默认每段 5 秒、预热 1 秒；整轮约 70 秒，其中 compile 冷跑占约 60 秒。快速验证可加参数：

```text
--quick                 每段 3 秒、预热 0.5 秒
--only clear,draws      跳过 upload 和 compile
--tag dxvk              结果文件名带标签
--out Z:\result.jsonl   指定输出文件
```

## 报告

```bash
python3 winetong/tests/gpu-stack-report.py .build/winetong/gpu-stack-results/*.jsonl
```

报告给出每段的分位数、`per-draw CPU`、compile 冷/热分位数，以及 `present-bound`、`cpu-bound`、`gpu-lag` 标签。`gpu-lag` 是事件完成延迟占帧时间的比例；WineD3D 下这个值会远大于 100%，因为 GL 命令在 CPU 侧串行执行，事件要等整条队列排空。

## 首轮基线（WineD3D，2026-11-28）

设备报告 `adapter=NVIDIA GeForce GTX 470`、`d3d11=7.0.6002.18107`，即 Wine 内置 D3D11，不是 DXVK。桌面 1400×920，4 个处理器。

| 阶段 | fps | frame p50 | draw p50 | present p50 | gpu 事件 p50 |
| --- | ---: | ---: | ---: | ---: | ---: |
| clear-vsync0 | 34.0 | 29.159 ms | 0.027 ms | 26.483 ms | 149.530 ms |
| clear-vsync1 | 26.6 | 29.768 ms | 0.029 ms | 28.447 ms | 166.232 ms |
| draws-1 | 33.1 | 28.098 ms | 0.179 ms | 26.622 ms | 158.078 ms |
| draws-100 | 32.6 | 29.806 ms | 0.673 ms | 28.322 ms | 88.618 ms |
| draws-1000 | 19.2 | 48.960 ms | 5.498 ms | 43.588 ms | 143.917 ms |
| upload | 25.2 | 37.709 ms | 0.207 ms | 1.678 ms | 79.226 ms |

- 每 draw 约 5.3 µs CPU，1000 次 draw 只增加约 5.3 ms；Present 始终占帧时间 89–98%。
- 1080p 纹理上传每帧 33.2 ms，约 250 MB/s；上传本身串行化了这一帧，Present 反而只花 1.7 ms。
- 冷编译 p50 918 ms、p95 1246 ms；热编译 p50 21 ms。首次使用管线是这套栈最大的单次卡顿来源。
- timestamp query 不可用；GPU 事件延迟是帧时间的 1.5–6 倍。

## DXVK（Wine 11 + Venus，2026-11-28）

DXVK 2.6.2 产品介质已装配并覆盖安装。首次运行在 `D3D11InternalCreateDevice` 处返回 `E_FAIL`。宿主 virglrenderer 缺少 `geometryStreams` 零号流适配：DXVK 固定请求 `transformFeedback=1`、`geometryStreams=1`，Venus 报告 `geometryStreams=0`，`vkCreateDevice` 返回 `VK_ERROR_FEATURE_NOT_PRESENT`，该错误被 DXVK 的外层 catch 丢弃。

重建带 `virglrenderer-venus-xfb-stream-zero.patch` 的宿主前缀和 worker 后，`d3d11-device-probe` 得到 `requested=b000 actual=b000 hr=00000000`、`WINETONG_D3D11_RESULT status=0`。

同一探针、同一 Pad、1400×920 的对比：

| 阶段 | DXVK fps | DXVK frame p50 | DXVK draw p50 | DXVK present p50 | WineD3D fps | WineD3D frame p50 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| clear-vsync0 | 335.7 | 2.600 ms | 0.016 ms | 2.192 ms | 34.0 | 29.159 ms |
| clear-vsync1 | 29.9 | 33.288 ms | 0.049 ms | 31.954 ms | 26.6 | 29.768 ms |
| draws-1 | 336.7 | 2.685 ms | 0.068 ms | 2.152 ms | 33.1 | 28.098 ms |
| draws-100 | 278.5 | 2.741 ms | 0.106 ms | 2.066 ms | 32.6 | 29.806 ms |
| draws-1000 | 241.9 | 3.806 ms | 0.398 ms | 2.972 ms | 19.2 | 48.960 ms |
| upload | 21.7 | 46.040 ms | 0.072 ms | 0.140 ms | 25.2 | 37.709 ms |

- 每 draw CPU：DXVK 0.330 µs，WineD3D 约 5.3 µs。
- 着色器首次使用：DXVK 冷缓存 p50 25.769 ms，热缓存 p50 3.691 ms；WineD3D 冷 p50 918 ms，热 p50 21 ms。DXVK 的磁盘管线缓存跨进程复用，两个 DXVK 数值分别来自首次和复用。
- 1080p 纹理上传：DXVK 每帧 46.0 ms，WineD3D 33.2 ms。上传是当前唯一明显慢于 WineD3D 的阶段。
- `D3D11_QUERY_EVENT` 的 GPU 完成延迟在 DXVK 下约为帧时间的 1.6–1.9 倍，Present 占帧内 CPU 的 75–84%。
- timestamp query 已可用。`gpu_time_ms` 记录整段（含预热）的 GPU 忙碌时间，约 6 s/阶段；旧版本只取结束时间戳，数值无效，现已改为起止两个时间戳相减。

## 1080p 映射写入对照（2026-12-02）

在同一台 SLG-W10 Pad 上使用 Maleoon 920 的 Venus。四组都使用 Vulkan type 1（`HOST_VISIBLE | HOST_COHERENT | HOST_CACHED`），staging buffer 的 `memoryTypeBits` 为 `0x7`。每组完成三轮，每轮 24 个计时样本和 3 次预热，81 次纹理回读均逐字节匹配。WineTong Linux 探针在绑定 GPU 后、启动 Wine 前运行，诊断包的内核与 Gadget worker 和常规包逐字节相同。数值为各轮分位数范围，单位为 ms。 [探针和复跑方法](../scripts/graphics-acceptance/README.md#native-vulkan-upload-comparison)

| 环境与复制方式 | 普通 RAM p50 | 映射写入 p50 | 映射写入 p95 | 上传 fence 等待 p50 |
| --- | ---: | ---: | ---: | ---: |
| Ulix Debian ARM64 `memcpy` | 0.96–1.03 | 1.13–1.16 | 1.19–1.32 | 2.62–2.86 |
| WineTong Linux x86-64 `memcpy` | 0.88–0.92 | 0.88–0.89 | 0.99–1.68 | 2.18–2.42 |
| WineTong Wine Vulkan，UCRT `memcpy` | 10.18–12.13 | 45.42–46.71 | 47.04–49.40 | 2.15–2.92 |
| WineTong Wine Vulkan，`REP MOVSB` | 1.09–1.99 | 1.10–2.04 | 2.18–49.39 | 2.70–2.98 |

直接调用 Wine Vulkan 即可复现先前 D3D11 探针约 46 ms 的映射写入。两份 PE 使用相同的 Vulkan 操作，替换诊断用例中的复制指令后，中位数降到约 1–2 ms。`REP MOVSB` 第二轮有 49.39 ms 和 63.39 ms 的映射写入样本，尾延迟仍需定位。已用反汇编确认随包 UCRT 的 `memcpy` 进入 `sse2_memmove`，长复制使用 `MOVDQU` 载入和 `MOVDQA` 存储。下一轮优先核查 Gadget 的向量访存及地址转换，分别统计普通页和 GPU 映射页的写入成本。产品收益以原版 Wine 和 DXVK 2.6.2 上的 `UpdateSubresource` p95 回归为准。 [DXVK 2.6.2 连续像素打包](https://github.com/doitsujin/dxvk/blob/v2.6.2/src/dxvk/dxvk_util.cpp)

### 每条访存指令的屏障成本

在 WineTong 常规包上，同一进程交替运行 UCRT、显式 SSE2 和 `REP MOVSB`，复用同一块 type 1 staging 映射。全量写入 p50 分别为 **46.70–46.93、46.58–46.73 和 1.69–1.85 ms**。固定在同一 4 KiB 页上反复写入同等字节数时，显式 SSE2 在普通 RAM 为 8.67–8.74 ms，在映射内存仍为 63.07–63.56 ms。405 次 GPU 纹理回读全部正确。这个差距在无需跨页的循环中仍存在。检查实机 worker 的反汇编，128 位向量访存的热路径每条指令退休前执行 `DMB ISH`，`REP MOVSB` 在同一条 guest 指令内进行按页分段的批量复制。

在同一台 Pad 的 Debian ARM64 Ulix 内，向同类 Venus type 1 staging 映射写入相同数据。五组均使用相同的四次 128 位读和四次写，只改变屏障位置。405 次 GPU 纹理回读全部正确。各轮 p50 范围如下，单位为 ms。

| `DMB ISH` 位置 | 普通 RAM | Vulkan 映射写入 |
| --- | ---: | ---: |
| 无 | 2.82–2.84 | 2.80–2.81 |
| 每次读后 | 9.21–9.51 | 11.71–11.74 |
| 每次 16 字节写后 | 5.15–5.28 | 39.62–39.68 |
| 每次读写后 | 8.50–8.63 | 44.07–44.19 |
| 每组 64 字节写后 | 4.06–4.64 | 9.42–9.45 |

逐次写屏障足以让映射写入耗时增加约 37 ms。每次读写都加屏障可重现 WineTong 慢路径的主要量级。降低屏障频率有明确的性能空间。下一步在 Gadget 中设计保持 x86 TSO 的访问序列，核对并发可见性、页边界和异常语义，再用原版 DXVK 的上传 p95 验收。ARM64 探针中的 64 字节对照只验证了性能。 [复跑方法](../scripts/graphics-acceptance/README.md#native-vulkan-upload-comparison)

### 保序优化候选筛选

Pad 上用同一 Vulkan staging 缓冲交替测 1080p 的 128 位读写。Ulix ARM64 的现有屏障序列 p50 为 44.06–44.31 ms。将写后的 `DMB ISH` 换成 `DMB ISHST` 后为 44.07–44.21 ms，改成写前 `DMB ISH` 后为 43.43–43.52 ms，改成写前 `DMB ISHST` 后为 43.38–43.53 ms。读后 `DMB ISHLD` 配合写前 `DMB ISH` 为 43.43–43.52 ms。这批微基准通过 405 次纹理读回。候选之间的差距低于 M6 性能验收门槛。 [Arm 屏障作用范围](https://support.arm.com/documentation/102336/0100/Limiting-the-scope-of-memory-barriers?lang=en)

签名宿主探针在 Maleoon 920 上测试了对齐的 `LDXP`/`STLXP` 128 位释放写入。每组先执行四次带原有屏障的读，再执行四次释放写入，并保留组末全屏障。原生 Vulkan 映射和跨 NativeBuffer FD 的 `MAP_SHARED` 映射各通过 225 次纹理读回。独占重试达到上限的次数为零。两种映射的释放写入 p50 为 136.53–141.91 ms，同组原有屏障的映射写入为 45.52–54.12 ms。宿主辅助向量也未报告 FEAT_LRCPC3，当前 Pad 无法使用该扩展的向量释放存储指令。 [Arm 向量存储指令约定](https://github.com/ARM-software/abi-aa/blob/main/atomicsabi64/atomicsabi64.rst)

宿主 Vulkan 内存类型 0 的属性为 `0x7`，支持 CPU 映射和一致访问。类型 1 的属性为 `0xb`，支持 CPU 缓存，需要显式维护 CPU 与 GPU 可见性。DMA、DMA 加 MMZ cache、MMZ cache 和 CPU read often 四种 NativeBuffer BLOB 的导入掩码都只有类型 1，无法直接提供现有 staging 的 `HOST_COHERENT` 契约。宿主 Vulkan 未提供 `VK_EXT_external_memory_host`，普通可缓存内存的导入方案在该 Pad 上也缺少入口。 [HarmonyOS NativeBuffer 属性](https://developer.huawei.com/consumer/cn/doc/harmonyos-references/capi-native-buffer-h/) · [Vulkan 宿主内存导入](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_external_memory_host.html)

本轮完成候选筛选。M6 仍需在保留 x86 内存顺序及 128 位访问语义的前提下获得可测收益，产品验收沿用原版 DXVK 的上传 p95、GPU 读回和实际画面。

### 缓存上传缓冲与提交前搬运（2026-12-03）

在 SLG-W10 Pad 上用 WineTong AMD64 Gadget、原版 Wine 11.0 和 1080p Vulkan 探针对照。直写和缓存两组的应用侧都调用原版 UCRT `memcpy`，映射均报告 Venus type 1（`0xe`，buffer mask `0x7`）。缓存组只把探针专用的上传缓冲映射到普通共享内存。Venus renderer 在 `vkQueueSubmit` 前把 8,294,400 字节搬到原 GPU allocation。探针在一次提交中完成纹理上传和回读，等待 fence 后逐字节核对，再复用缓冲。读回和其他分配沿用原映射。 [Vulkan 提交与内存域](https://docs.vulkan.org/spec/latest/chapters/synchronization.html#synchronization-submission-host-writes) · [复跑方法](../scripts/graphics-acceptance/README.md#cached-upload-mapping-experiment)

每组预热 9 次，计时 72 次，81 次完整纹理回读全部匹配。表内单位为 ms，分位数按每组 72 次合并计算。端到端包含 UCRT 写入、提交、宿主搬运及 fence 等待。

| 路径 | UCRT 写入 p50 | 宿主搬运 p50 / p95 | 端到端 p50 / p95 |
| --- | ---: | ---: | ---: |
| 直接写 GPU 映射 | 46.77 | — | 52.13 / 71.06 |
| 缓存写入，宿主 `memcpy` | 11.01 | 38.15 / 44.88 | 57.16 / 67.91 |
| 缓存写入，宿主 ARM64 向量搬运 | 12.33 | 40.17 / 45.73 | 61.13 / 71.48 |

前两组在同一个诊断 HAP 上运行。向量组使用同一镜像和内核，宿主搬运每轮执行四次 128 位读和四次写，整段搬运后执行一次 `DMB SY`。同一向量诊断包随后复测直写，三轮端到端 p50 为 51.74–52.30 ms，再次通过 81 次纹理回读。两种缓存映射均将 UCRT 写入的 p50 降低约 35 ms，宿主额外搬运抵消了收益，p95 未达到 M6 的 10% 改善门槛。分别保留两组的宿主 `upload_shadow_mapped` 和 81 次 `upload_shadow_copy_ns` 记录。 [直写](../.build/graphics-acceptance/cached-staging-upload/direct-summary.tsv) · [宿主 memcpy](../.build/graphics-acceptance/cached-staging-upload/cached-summary.tsv) · [宿主向量搬运](../.build/graphics-acceptance/cached-staging-upload/vector-summary.tsv) · [直写复测](../.build/graphics-acceptance/cached-staging-upload/direct-repeat-summary.tsv)

该实现依赖缓冲每轮全量覆盖、GPU 只读且等待 fence 后复用。通用 Vulkan 映射还须处理子分配、部分更新、别名、跨队列访问和设备写回。本轮结果支持保留现有直接映射。若后续验证能让 GPU 在明确的缓存同步后直接消费同一块缓存内存，可以重新评估这条路线。 [诊断补丁](../scripts/graphics-acceptance/venus-upload-shadow-probe.patch) · [Venus 映射约定](https://docs.mesa3d.org/drivers/venus.html#vk-memory-property-host-visible-bit)

### GPU 直接读取缓存 NativeBuffer（2026-12-03）

SLG-W10 Pad 的 Maleoon 920 可以直接读取先由 HarmonyOS 分配、再导入 Vulkan 的缓存 NativeBuffer BLOB。CPU 使用该缓冲的 FD 建立 `MAP_SHARED` 映射，以 `DMA_BUF_IOCTL_SYNC` 的 START/END 包围每次写入。Vulkan 在 foreign queue family 和图形队列间交接缓冲，直接从同一块内存上传 1080p 纹理。等待 fence 后逐字节核对回读，再复用缓冲。NativeBuffer 配置使用 `MEM_DMA | MEM_MMZ_CACHE`，导入选择 type 1（`0xb`，可映射、可缓存、非一致）。 [探针与复跑方法](../scripts/graphics-acceptance/README.md#direct-gpu-reads-from-cached-native-memory) · [Linux dma-buf 缓存同步](https://docs.kernel.org/driver-api/dma-buf.html)

各组的 ARM64 测试循环均在每次 16 字节读写后执行 `DMB ISH`，每轮预热 3 次并计时 24 次。下表为各次运行的端到端分位数范围，单位为 ms。每种方式都通过逐字节回读。直写一致内存和 NativeBuffer 导入后的 FD 写入各测三轮，对照轮换执行。

| 分配与映射方式 | 同步方式 | p50 | p95 |
| --- | --- | ---: | ---: |
| Vulkan 一致内存 `vkMapMemory` | 提交 | 58.17–72.70 | 81.22–96.40 |
| Vulkan 非导出缓存内存 `vkMapMemory` | Vulkan flush | 13.03 | 16.86 |
| 缓存 NativeBuffer 导入后 `vkMapMemory` | Vulkan flush | 68.14 | 88.47 |
| 缓存 NativeBuffer 导入后 FD 映射 | DMA-BUF 同步 | 12.01–12.47 | 14.19–17.01 |
| Vulkan 缓存内存导出后 `vkMapMemory` | Vulkan flush | 73.70 | 81.40 |
| Vulkan 缓存内存导出后 FD 映射 | DMA-BUF 同步 | 78.71 | 98.15 |

最快的共享映射三轮共通过 81 次回读，缓存同步 p50 为 0.29–0.36 ms。Vulkan 分配后再导出 FD，即使报告相同的 Vulkan type，实测写入仍较慢。以上为宿主 ARM64 对照数据。下一道验收是在 UML 中把一个探针专用的上传缓冲映射到导入后的同一 FD，验证 guest 写入和 renderer 同步的交接，再对照原版 Wine/DXVK 的上传性能。产品化还要定义部分更新、缓冲复用与设备写回的可见性。当前探针按显式 DMA-BUF 所有权和缓存同步工作。 [原始结果汇总](../.build/graphics-acceptance/native-cached-direct/summary.tsv)

## 待补

- 宿主侧显示序列计数：在 `DesktopSession::Present` 处累计 `FrameNotice.sequence`，把每秒实际上屏帧数写到共享文件，探针在每段前后读取。这样能区分 guest Present 返回和宿主真正出图。
- D3D9、D3D10.0、D3D10.1 和 D3D11.1 在 Wine 11 + 修复后宿主的矩阵复验；本文只覆盖 D3D11.0。
- 输入到像素的端到端延迟：注入点击，宿主连续抓屏，算像素变化时间差；与本文的帧内分解互补。
