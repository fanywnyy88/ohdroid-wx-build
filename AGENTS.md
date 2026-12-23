# 项目维护约定

当前目标是在 HarmonyOS arm64 PC/2in1 上运行无 JIT 的 UML Linux。仓库维护内核定制、OHOS 宿主运行时、HAP 源码和各层之间的构建契约。开发流程见[维护与构建指南](docs/maintenance.md)。

## 源码归属

- `kernel/` 管理上游版本、补丁序列、内核配置、离线构建入口与内核产物描述。Linux checkout 是由固定输入重建的工作副本，放在 `.build/`。
- `runtime/` 管理可独立用 OHOS NDK 构建和测试的 C/C++ 与汇编。向应用提供小型 C ABI，内部按 loader、宿主服务、内存、CPU 和设备划分职责。
- `app/` 管理 ArkTS、应用生命周期、控制台及设备通信、N-API 绑定、资源以及 Hvigor 打包和签名。保留 P1 作为对照，UML 运行库由 App 内的专用原生线程调用。
- 同一份接口声明只设一处权威来源。内核与 runtime 的桥接 ABI、runtime 与 app 的公开 ABI 各自维护版本。字段布局、错误码及资源生命周期属于 ABI 契约。

## 变更与验证

- 内核改动在本地 Linux 派生分支上按主题提交，再导出到本仓库的 OHOS overlay 及顺序清单。验收时在干净基线重放并核对最终源码树。每次升级先更新固定的上游身份，再单独处理本地补丁冲突。
- 复用上游文件时记录项目、完整 commit、原始路径并保留原许可和版权声明。生成的补丁和 ABI 副本由各自的生成入口维护。
- Kbuild 构建内核，CMake 构建 OHOS native target，Hvigor 装配 HAP。HAP 构建消费明确选定的内核和运行时产物。构建机工具、freestanding 内核对象及 OHOS libc 宿主对象使用各自的构建环境。
- 变更验收提供对应的源码重放、NDK 编译、ELF/包检查或真机日志。短期验收以只读签名代码和 gadget 执行为准，所有 native 产物均检查目标架构和依赖。
- 源码、配置模板、锁定清单及必要的验证脚本进 Git。SDK、构建缓存、Linux checkout、HAP、临时研究材料和签名凭据使用本地路径。真机安装或运行按用户指示执行。
