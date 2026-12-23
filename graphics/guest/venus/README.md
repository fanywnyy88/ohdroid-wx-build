# UML Linux guest Venus 驱动

这里维护 Mesa Venus ICD、运行时着色器转换、源码版本锁和 Linux Vulkan 回归。它在 UML guest 中通过 DRM/Virtio-GPU 与 HarmonyOS 宿主的 Venus renderer 通信。内核补丁和宿主 renderer 分别在 `kernel/`、`runtime/` 维护。产品装配消费匹配其 guest 的 ICD、JSON 和第三方许可。 [宿主图形栈](../../../docs/android-gpu-port.md)

## 构建 Ubuntu AMD64 ICD

从仓库根目录执行。`archives` 是本地归档缓存目录，`sysroot` 是与 Ubuntu AMD64 guest 配套的开发 sysroot，包含 GCC 15 的交叉链接输入。`sources.tsv` 锁定 Mesa 26.0.8、Ubuntu 打包补丁和 BCn 着色器源码。已缓存归档可离线重放，每次重放使用新的源码目录。

```sh
venus=graphics/guest/venus
work=.build/guest-venus-amd64
bash "$venus/prepare-source.sh" "$archives" "$work/source"
bash "$venus/build.sh" "$work/source" "$sysroot" "$work/build" "$work/icd"
```

构建使用 Meson 1.4 或更新版本。可用 `UML_VENUS_CC`、`UML_VENUS_CXX`、`UML_VENUS_LD`、`UML_VENUS_AR`、`UML_VENUS_STRIP`、`UML_VENUS_MESON` 和 `UML_VENUS_GCC_DIR` 指定工具及链接输入。产物目录包含 `libvulkan_virtio.so`、`virtio_icd.json` 和相关许可。

应用可以为选定的 guest 进程设置 `UML_VENUS_GRAPHICS_COMPAT=1`，启用目前成套验收的 BCn、双源混合、视口及 transform feedback 兼容路径。该选项采用与此前产品环境相同的驱动选项组合。普通 Vulkan 客户端沿用默认能力，定向诊断仍可按需设置 `VN_DEBUG`。兼容路径的可用范围以实际验收为准。 [兼容配置](graphics-compat-profile.patch) · [已验收范围](../../../docs/winetong-dxvk-acceptance-status.md)

## 实验构建与验证

- `UML_VENUS_QUEUE_DIAGNOSTIC=1` 在源码重放时加入队列诊断。
- `UML_VENUS_TESS_EXECUTION_BUILD=1` 在源码重放时加入细分、查询重放及队列路径，需主机 `glslc` 和 `spirv-val`。使用独立的源码和构建目录。
- `UML_VENUS_TESS_EXECUTION_VERTEX_FIXTURE` 可为定向诊断传入一个已经验证的顶点 SPIR-V 文件。原版 DXVK 着色器的提取、身份和测试场景在产品验收文档维护。 [WineTong 驱动兼容记录](../../../docs/winetong-vulkan-compatibility.md)

`tests/build-gpu-smoke-amd64.sh AMD64_SYSROOT VIRGL_HEADERS_DIR OUTPUT_DIR` 构建 Linux Vulkan 和 Virgl 回归。设置 `UML_VENUS_MESA_SOURCE` 可编译需调用 Mesa 转换代码的定向回归。帧结果、查询反馈和 fence 在 guest 验证，独立的 Vulkan 软件实现可作对照。原版 DXVK 的端到端验收与已知限制见 [WineTong Pad 验收](../../../docs/winetong-dxvk-acceptance-status.md)。

### openEuler ARM64 构建机的软件对照

在 openEuler 24.03 SP1 的 Mesa 24.0.3 和 LLVM 17.0.6 上，lavapipe 能加载 Vulkan 设备。创建图形流水线时，LLVM ORC 按进程全局范围查找符号，默认由 Vulkan 装载器间接加载的 LLVM 在该范围内不可见。从 `build-tessellation-variable-patch-probe.sh` 生成的输出目录运行，给该测试进程预加载系统 LLVM。

```sh
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.aarch64.json \
LD_PRELOAD=/usr/lib64/libLLVM-17.so \
  ./probe --runtime-patch-control-points
```

可追加 `--padded-input`、`--native-input` 或 `--instance-divisor 0`、`1`、`2`。这些设置只用于此构建机的原生软件对照。
