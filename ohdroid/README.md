# Ohdroid

Ohdroid 在 HarmonyOS 上通过无 JIT 的 AArch64 User Mode Linux 运行 LineageOS 24（Android 17）。包名为 `app.hackeris.ohdroid`。

当前版本打通启动链：内核从发行版的 `init_boot` ramdisk 进入 first-stage init，挂载只读 EROFS 系统分区，并从稀疏数据盘初始化 `metadata` 和 `userdata`。应用在 Android 显示链路接通前显示内核和 init 控制台输出。

## 构成

| 项目 | 内容 |
| --- | --- |
| 发行版 | LineageOS 24 r39（Android 17），arm64，4 KiB 页 |
| 系统盘 | 只读 GPT，五个 EROFS 分区加 `init_boot`/`recovery` |
| 数据盘 | 4 GiB 稀疏 GPT，首次启动由 Android 格式化 |
| 执行后端 | AArch64 gadget，无 JIT |
| 系统组件 | 默认不安装 root；设置里可启用 Magisk v31.1；首次启动安装 microG 0.3.18 |
| 内核 | 已重放的 OHOS 内核树，`ohdroid/kernel/first-stage.tsv` |

`android-system.img` 约 1 GiB，作为 rawfile 随 HAP 提供，首次启动复制到应用文件目录；`android-data-seed.img.gz` 是稀疏数据盘的压缩种子，随 HAP 提供。固定的发行版归档与摘要记录在 `ohdroid/guest/android/archive.sha256`。

## 构建

```bash
work="$PWD/.build/ohdroid"
export DEVECO_SDK_HOME=/path/to/sdk
OHDROID_MICROG_APKS=/path/to/microg-apks \
bash ohdroid/scripts/build-android.sh "$work" /path/to/Kernarium /path/to/ndk \
  /path/to/replayed/ohos-linux /path/to/slirp "$work/android-release.tar.gz" /path/to/agc-signing.json
```

脚本依次准备 Android 介质、构建内核、从固定的 virglrenderer 源码和 Kernarium vrend 补丁链构建图形前缀、构建 gadget worker、装配 HAP 并签名。内核输入树必须是与 `kernel/mainline-6.18/ohos-patches/series.tsv` 一致的干净重放。镜像的 EGL、Vulkan 与 gralloc 都通过 Virtio-GPU 的 Virgl/Venus 工作，gralloc 缓冲是宿主共享内存承载的 Virgl blob，因此 worker 链接带 Venus 和 vrend 补丁链的 virglrenderer；只有 2D 设备时 SurfaceFlinger 会在启动中 abort。

介质步骤从发行包取出原版 `init_boot` ramdisk 和 Magisk 版 ramdisk，分别用于默认启动和 root 启动。Magisk、microG Services、microG Companion 三个 APK 以原文件名打包到 `rawfile/provision/`，安装时通过文件描述符传到客体 Android。Magisk 条目在清单中标为仅限 root 模式。构建需要 `OHDROID_MICROG_APKS` 指向存放两个 microG APK 的本地目录；`prepare-media.py` 按 `microg.env` 校验大小、SHA-256、包名、版本和签名证书，APK 不入库。发行包缺少 root 文件或 microG 输入不符时构建失败。

首次安装时 root 默认关闭。在「系统组件」里打开「启用 root（Magisk）」后，重新启动 Android 即可在虚拟设备内使用 root，并在 Magisk 的「超级用户」页面管理授权。关闭开关后，下一次启动使用原版 ramdisk。已安装的 Magisk App 和模块数据保留在数据盘，可在 Android 中手动卸载 App。

品牌步骤还会重建 system 分区，并把 `product` 和 `system` 属性里的 `ro.product.locale` 都设为 `zh-Hans-CN`；首次启动实际生效的是 product 属性源，新数据盘首次启动的默认语言是简体中文。

默认装配 HEAD；迭代未提交改动时设 `OHDROID_STAGE_SOURCE=tree`。`OHDROID_SKIP_KERNEL=1` 复用已有内核，`OHDROID_SKIP_GRAPHICS=1` 复用已有图形前缀。Ohdroid 固定使用 gadget worker；镜像的 32 位用户态需要 AArch32，A64 JIT 后端不提供该路径，因此不提供 JIT 包。

### Ohdroid 品牌镜像

常规构建默认打包 Ohdroid 品牌镜像。构建机首次配置时，将工具和密钥路径写入 `ohdroid/.local/android-branding.json`。`OHDROID_BRANDING_CONFIG` 可以指定另一份配置。缺少配置时构建会报错。配置示例：

```json
{
  "aapt2": "/path/to/aapt2",
  "apksigner": ["java", "-jar", "/path/to/apksigner.jar"],
  "mkfs.erofs": "/path/to/mkfs.erofs",
  "dump.erofs": "/path/to/dump.erofs",
  "fsck.erofs": "/path/to/fsck.erofs",
  "key": "/path/to/ohdroid-branding.pk8",
  "cert": "/path/to/ohdroid-branding.pem"
}
```

该配置和专用 Android 覆盖包签名密钥存于本地，后续构建使用同一套密钥。`aapt2` 和 EROFS 工具也可从 `PATH` 读取。构建机需要支持 Zstandard、文件所有者和 `security.selinux` 扩展属性的 Linux 文件系统，提取与重建 `product` 分区时使用 root 或 `sudo -n` 保留 Android 文件元数据。

`prepare-branding.py` 使用固定 r39 镜像和 `kernarium.rev` 对应的上游设置向导翻译。Ohdroid 覆盖包替换首次启动的名称和欢迎画面。`product` 分区中的品牌和型号改为 `Ohdroid` 和 `Ohdroid Virtual Device`。GPT 重新装配后逐个验证分区，允许重建 `product` 和 `system`，后者只修改默认语言属性。需要原版 r39 对照包时，显式设置 `OHDROID_ANDROID_IMAGE=upstream`。

Ohdroid 镜像在 `/product/overlay` 装入 `OhdroidConnectivity.apk`。覆盖包让 Android `NetworkStack` 用华为 `connectivitycheck.platform.hicloud.com/generate_204` 做 HTTP 和 HTTPS 联网探测，回退探测也使用同一服务。

应用根据打包的镜像摘要判断是否更新系统盘，复制时使用 HAP 提供的资源长度，继续使用已有数据盘。品牌构建携带经校验的原版系统盘摘要以及 `guest/android/snapshot-compatibility.tsv` 中对应的历史品牌镜像摘要。r39 更新联网探测配置后可恢复原版及上一版 r39 品牌镜像的快照。r33 快照仍按原系统盘摘要保存，切换到 r39 后无法直接恢复。

### Android AArch64 AOT

构建 r39 的 AOT 版本时，将 Kernarium `andarium-1.3` 发布中的
`lineage24-mainline6.18-4k-20261214-los24-r39-aot.tar.gz` 解包到构建目录，将
`OHDROID_AOT_ARTIFACT` 指向包含 `artifact.json`、`blob.bin`、`manifest.json`
和 `licences.json` 的目录，再执行同一构建命令。构建用固定 Kernarium 源码中的
`release_artifact.py verify` 核对上游接受的摘要、生成器和实际打包的发行版。r39 随包的 AOT 使用格式 5。AOT
代码作为 worker 的只读可执行 ELF 段随 HAP 签名，运行时在 AArch64 gadget 执行器中
按页验证和执行。AArch32 和未覆盖的代码由 gadget 执行。

带 AOT 的包在 r39 系统盘匹配时自动启用。真机对照可在启动应用时传
`--ps env.DARWIN_UML_AOT 0`，下一次对照先结束应用进程。hilog 的 `UMLAOT`
记录会话选择和第一次完成的 AOT 入口，两条记录可区分选择成功和实际执行成功。
发包前核对 HAP 中 worker 的 AArch64 ELF、R-X 载入段及 gadget 签名权限，并用同一
包和系统数据盘在设备上交替测量启动和应用冷启动。

默认品牌镜像支持 AOT。带 AOT 的品牌构建先按原版 r39 验证已发布的 AOT，再逐分区验证品牌镜像，并检查 AOT 的输入清单。当前清单只从 `system`、`vendor` 及 `system` 内的 APEX 读取代码；品牌步骤只改 `product` 分区和 `system/build.prop` 的语言，列出的代码文件保持原样。通过这些检查后，应用的磁盘选择条件使用品牌镜像摘要，AOT blob 和其中的原版发布身份继续用于运行时校验。将来 AOT 清单涉及 `product` 时，需要为新镜像另外生成并接受对应的产物。

## 安装和启动

```bash
hdc -t <hdc设备> install -r "$work/stage/ohdroid/entry/build/default/outputs/default/entry-default-signed.hap"
```

应用启动后自动进入 Android 会话，页面显示控制台输出和退出状态。

## 调试

启动参数 `--ps env.NAME VALUE` 在会话启动前变成 worker 进程的环境变量。ohdroid 识别三个：

| 参数 | 作用 |
| --- | --- |
| `env.OHDROID_ADB 1` | guest 的 adbd 改为监听 TCP 5555、免授权，宿主回环 5555 经 slirp 转发到 guest；配合 `hdc fport tcp:5555 tcp:5555` 和 `scripts/padb.py` 在 guest 里跑 `getevent`、`logcat`、`dumpsys`。只在诊断启动时开启，产品启动不转发任何端口。 |
| `env.OHDROID_CPUS N` | 覆盖应用的 vCPU 数（默认 6）。 |
| `env.OHDROID_MEMORY_GIB N` | 覆盖 guest 内存（默认 6 GiB）。 |

构建机是 aarch64 时没有可用的 adb 二进制，`scripts/padb.py` 直接讲 ADB 线协议（raw shell 模式）：

```bash
hdc -t <hdc设备> shell aa start -a EntryAbility -b app.hackeris.ohdroid --ps env.OHDROID_ADB 1
hdc -t <hdc设备> fport tcp:5555 tcp:5555
python3 ohdroid/scripts/padb.py 127.0.0.1 5555 shell -t 30 "dumpsys gfxinfo org.lineageos.setupwizard framestats"
```

guest 的时钟与宿主同源，logcat 时间是 UTC。
