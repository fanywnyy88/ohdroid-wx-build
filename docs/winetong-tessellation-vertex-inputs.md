# WineTong 细分的顶点输入

## 现有契约

DXVK 2.6.2 按 D3D 输入签名分配 Vulkan location，按输入槽绑定缓冲，保留 `VkFormat`、属性偏移、输入频率及实例步进率。它在图形管线中压紧 Vulkan binding 编号，从 `IASetVertexBuffers` 取得实际 stride，再在命令缓冲中绑定。一个 binding 可以承载多个属性，多个 binding 可以具有不同频率。 [DXVK 输入布局](https://github.com/doitsujin/dxvk/blob/v2.6.2/src/d3d11/d3d11_device.cpp#L665-L755) · [DXVK 管线布局](https://github.com/doitsujin/dxvk/blob/v2.6.2/src/dxvk/dxvk_graphics.cpp#L65-L151)

Venus 的细分提交沿用原始绘制和状态快照，用 GPU 执行 VS、TCS 和 TES 的计算版本，再按面片顺序栅格化。当前 VS 至 TCS 的接口是 location 0 的 `vec3`，TCS 至 TES 的逐控制点和逐面片接口也有独立限制。改变输入缓冲布局无需改变这些阶段间接口。接受更多 VS 输入，与推广 VS 输出、TCS/TES 衔接是两项可独立验证的工作。 [细分转换](../graphics/guest/venus/vn_tess_lower.c) · [分批提交](../graphics/guest/venus/vn_ordered_submit.inc)

现已支持单个 `R32G32B32_SFLOAT` 属性使用非零 binding、属性偏移、静态或动态 stride。提交前核对实际绑定范围，复制至原有紧密排列的 `vec3` 输入区。紧密布局仍用一段复制，其余布局每个顶点一段，最多 32 段，GPU 输入区维持 384 字节。绑定范围只需覆盖最后一个属性。未经跟踪的 stride、不适用的缓冲或越界继续交给原生提交。 [输入录制](../graphics/guest/venus/vn_tess_execution_record.inc)

## 已接入的逐顶点路径

细分管线现在共享普通顶点重放的原生点列表捕获。捕获按原始 `VkFormat`、各 binding 的当前缓冲区、偏移、范围和步长提取数据。驱动用同一份记录布局生成捕获及计算着色器，回放应用 VS，再交给现有的 TCS/TES。每笔应用绘制的临时记录跟随有序切分的生命周期。提交按原始实例和面片顺序生成有界批次。非索引入口保持 `firstVertex`，索引入口保留原缓冲、索引类型、`firstIndex` 和有符号 base vertex，VS 从捕获值取得 `VertexIndex`。 [捕获着色器](../graphics/guest/venus/vn_vertex_replay.c) · [细分录制](../graphics/guest/venus/vn_tess_execution_record.inc) · [提交](../graphics/guest/venus/vn_ordered_submit.inc)

这一批支持单采样、至多 32 个 32 位标量或向量属性、逐顶点和逐实例 binding、动态绑定步长以及 16 位和 32 位索引。原生宿主必须启用 transform feedback 和 `drawIndirectFirstInstance`。整体动态输入状态、GS 或应用流输出与私有捕获的组合留给后续。属于这些组合的管线、缺失状态及超出批次容量的绘制走原生入口。紧密单属性路径使用 384 字节输入区。 [管线选择及设备限制](../graphics/guest/venus/vn_tess_execution_pipeline.inc)

## 逐实例 binding 的分批

原生捕获管线继承应用的 vertex binding、divisor 扩展状态及运行时 stride。默认 divisor=1，每个物理批次按已执行实例数推进 `firstInstance`。divisor=0 总是取原 `firstInstance` 的记录，divisor 大于 1 从原 `firstInstance` 加上该实例在应用绘制内的序号除以 divisor。任一 binding 使用非 1 的 divisor 时，完整的应用绘制只允许一次物理捕获，直接保留首实例及分频起点。越界检查使用 `instanceCount <= patchLimit / patchesPerInstance`，避免乘法溢出。若一个应用多绘制中的任一参数超出范围，所有参数在执行任何翻译批次前交给原生后缀。 [提交预检](../graphics/guest/venus/vn_ordered_submit.inc) · [实例地址计算](https://docs.vulkan.org/spec/latest/chapters/fxvertex.html#fxvertex-input-address-calculation)

`VK_EXT_vertex_attribute_divisor` 支持 `firstInstance` 对取数地址的偏移。KHR 与 Vulkan 1.4 的设备以 `supportsNonZeroFirstInstance` 表示这项能力。capture 使用同一设备和应用输入状态，保留合法的非 1 divisor 绘制原本的 `firstInstance`，因此包括仅提供 EXT 接口的设备也遵循应用绘制的取数规则。 [EXT 扩展](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_vertex_attribute_divisor.html) · [KHR 扩展](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_vertex_attribute_divisor.html)

## 通用输入的分批设计与后续边界

1. 复用普通顶点重放的 `generate_capture` 和原生捕获管线。为消费的 32 位标量及向量生成点列表 VS，按同一入口的 SPIR-V ID 建立记录字段。原生宿主从应用的 vertex 和 index buffer 取数，按原始 `VkFormat` 处理归一化、整数符号扩展、格式分量补全及可用的鲁棒性。捕获沿用原布局与动态 stride，按绘制次序保存 `VertexIndex` 和转换后的属性。需要整套动态布局时再接入 `vkCmdSetVertexInputEXT` 的状态重放。 [捕获着色器](../graphics/guest/venus/vn_vertex_replay.c) · [原生顶点读取](https://docs.vulkan.org/spec/latest/chapters/fxvertex.html) · [图元顺序](https://docs.vulkan.org/spec/latest/chapters/drawing.html#drawing-primitive-order) · [变换反馈](https://docs.vulkan.org/spec/latest/chapters/vertexpostproc.html#vertexpostproc-transform-feedback)
2. 在有序提交的私有批次中录制一次无附件、关闭光栅化的捕获，置于应用查询恢复之前。原始参数由前缀同步冻结。捕获结束后用 `TRANSFORM_FEEDBACK_WRITE` 到 `COMPUTE_SHADER/SHADER_READ` 的屏障，再按 `实例 × 每实例输入数 + 面片内控制点` 读取原生记录。复用现有 VS 计算入口执行应用算术和 UBO 访问，把结果写入原有 VS→TCS 缓冲。直接记录的 VertexIndex 保留重复索引、非零 firstVertex 和带符号 baseVertex 的结果。首批仍使用已有 VS 输出及 TCS/TES 接口。支持更多输出前，应通过相同的 location/component、类型和数组层级描述验证两侧，并统一计算每面片存储量。 [现有有序录制](../graphics/guest/venus/vn_ordered_record.inc) · [Vulkan 内存同步](https://docs.vulkan.org/spec/latest/chapters/synchronization.html)
3. 逐实例 binding 的 divisor=1 可以随现有批次推进 `firstInstance`。divisor=0 恒取原 `firstInstance`，divisor>1 读取 `firstInstance + floor(localInstance/divisor)`。非 1 的 divisor 先限制一个物理批次，该批次按完整原始参数捕获。将来扩大此类绘制时，固定原始实例范围完成 GPU 捕获后再按范围消费，或逐 binding 明确重基址和相位。分批间复用临时区前需确认写入已完成。内部间接调用同样受 `drawIndirectFirstInstance`、`supportsNonZeroFirstInstance` 约束。 [实例地址计算](https://docs.vulkan.org/spec/latest/chapters/fxvertex.html#fxvertex-input-address-calculation) · [绘制参数约束](https://docs.vulkan.org/spec/latest/chapters/drawing.html)
4. 每批至多 `16 * 32 = 512` 条捕获记录。记录上限由设备的 XFB stride、输出分量、缓冲大小和 `maxStorageBufferRange` 共同限定。D3D11 的 32 个四分量属性加一字 VertexIndex，理论暂存上限为 `512 * 516 = 264192` 字节，设备限制可进一步收紧。整笔绘制在首个翻译批次前预检接口、draw 参数和内存上限。支持的宿主沿用原生回退，确保一笔绘制只执行一次。宿主无原生细分时应把该组合报告为验证缺口，不能将原生回退计作 Pad 支持。增加内部捕获时也应通过 XFB 写入计数和重复提交用例检查数据完整性，未完整捕获不得发布统计。 [当前面片容量](../graphics/guest/venus/vn_tess_batch_layout.h) · [XFB 设备限制](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceTransformFeedbackPropertiesEXT.html)

非 1 divisor 的跨批取数、完整动态布局、更多 VS/TCS/TES 接口以及应用流输出和私有捕获的组合均需要各自的差分验收。通用路径的对照覆盖 `R8G8_UNORM`、`R16_SINT`、`R16_UINT`、浮点属性组合，跨 binding 偏移及 stride 重绑，并覆盖非索引与 16/32 位索引、非零 base vertex/instance、重复索引、实例除数 0/1/2 和批次边界。先以具备原生细分的 lavapipe 对照完整图像、VS/TCS/TES 数据和统计，再用 Pad 对照驱动的真实执行及画面。最后让未经修改的 DXVK 2.6.2 用符合原版 D3D11 输入布局的用例复跑。原生索引绘制可重用顶点缓存，VS 调用计数可能少于 replay 的输入条目数。比较统计时应区分检测到的 IA、应用 VS 和内部捕获三类计数。 [Vulkan 流水线统计语义](https://docs.vulkan.org/spec/latest/chapters/queries.html#queries-pipestats)

## 当前验证

`build-tessellation-variable-patch-probe.sh` 构建 `venus-isoline-execution`，然后运行 `--runtime-patch-control-points --padded-input`。探针同时使用 binding 3、缓冲偏移 4 字节、属性偏移 8 字节、动态 stride 24 字节及 `firstVertex=1`，绑定范围正好在最后一个属性结束。lavapipe 两组图像的像素差均为 0，IA 为 6 个输入、2 个面片，TCS 为 2 次，TES 为 40 次，裁剪输入与输出均为 32。紧密布局回归相同。该用例在 Pad 启用 Venus 细分执行时，还应看到两条 `instances=1 batches=1 control=2 evaluation=40` 日志，以确认使用新驱动路径。 [着色器与探针构建](../graphics/guest/venus/tests/build-tessellation-variable-patch-probe.sh) · [实测入口](../graphics/guest/venus/tests/venus-isoline-execution.c)

使用现有 `venus-vertex-uav` 在 lavapipe 对照普通原生绘制和 `generate_capture` 重放。用例包含四个属性、两个 binding、动态 stride 和逐实例值，分别通过非索引、16 位和 32 位索引的像素与 UAV 检查。这组结果验证了提取共享捕获生成器后，普通顶点重放的像素和 UAV 行为。 [普通顶点捕获用例](../graphics/guest/venus/tests/venus-vertex-uav.c)

用 `--runtime-patch-control-points --native-input` 对照实际原生 VS/TCS/TES 与生成的捕获和计算管线。用例使用两条稀疏 binding、动态 stride、`R32G32_SFLOAT`、`R8G8_UNORM`、`R16_SINT` 和 `R16_UINT`。非索引组从顶点 1 开始，索引组用 32 位索引、偏移、`firstIndex=1` 和 base vertex −2，两组均取 `firstInstance=4`。lavapipe 验证六条捕获记录的输入次序、六个 VS 控制点、两次 TCS、四十次 TES、32 个裁剪输入和输出，以及 193 个绘制像素和零差异。Pad 验收要看到 `vertex-capture=1`，以及原始非索引、索引两笔各自通过 Venus 有序执行。 [探针构建](../graphics/guest/venus/tests/build-tessellation-variable-patch-probe.sh) · [对照入口](../graphics/guest/venus/tests/venus-isoline-execution.c)

`--runtime-patch-control-points --instance-divisor 0|1|2` 分别在非索引和 32 位索引入口使用 `firstInstance=5`、四个实例。每组校验 24 条捕获的顺序和 VS 控制点，TCS/TES 为 8/160，裁剪输入和输出为 128/128。lavapipe 的 divisor 0、1、2 分别绘制 204、365、269 个像素，与各自原生细分参考零差异。divisor=1 的显式捕获拆为首实例 5 和 7 的两笔间接绘制。探针同时核对单批容量恰好用完、超出一个实例及 `UINT32_MAX` 的预检结果。 [构建和运行入口](../graphics/guest/venus/tests/build-tessellation-variable-patch-probe.sh)
