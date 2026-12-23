# 将鸿蒙输入法接入 X11 应用

Ulix 和 WineTong 共用鸿蒙系统输入法接入。桌面显示时，HAP 订阅 Virtio-vsock 上的焦点事件。guest XIM 服务推送当前焦点及其变化，HAP 根据焦点绑定输入法，用户开启「自动拉起输入法」后，符合条件的编辑焦点才会弹出系统键盘。选词确认、退格、删除和回车通过同一条连接带着焦点编号回到 guest。焦点已经变化时，guest 丢弃旧编辑操作。

Ulix 使用 XIM 焦点。WineTong 的 XIM 焦点可能只对应整个窗口，自动显示还需要 guest 保活程序报告可编辑的 Win32 Edit 或 RichEdit 控件。两款应用的开关默认关闭，保存在各自的应用设置中。工具栏的虚拟键盘提供方向键、功能键和快捷键。

## 构建

- Ulix 磁盘构建默认在 guest rootfs 内运行 `graphics/guest/x11-ime/build-in-rootfs.sh`，用目标发行版的 gcc、`libxcb1-dev` 和 `libxcb-imdkit-dev` 编译，完成后移除这些开发包；宿主不需要 xcb 开发包。外部交叉构建可运行 `build.sh OUTPUT`，再通过 `UML_X11_IME` 传给 `ulix/scripts/build-guest-disk.sh`。产物应为 Linux ELF，Ulix 用 aarch64，WineTong 用 x86-64。新 worker 和内核需按 `ulix/kernel/desktop.tsv` 重新构建，启用 Virtio-vsock。
- WineTong 要先用 `winetong/guest/build-rootfs.sh` 更新 base，再通过 `UML_X11_IME` 把 x86-64 产物传给 `winetong/scripts/stage-product-media.sh`。同时用 `winetong/guest/build-keep-alive.sh` 重建保活程序，并通过 `WINETONG_KEEPALIVE_EXE` 装入镜像。新 base 带 XIM 运行库及中文字体，控制服务把 XIM 环境传给应用库启动的程序。未配置字体的内置记事本默认用文泉驿正黑显示中文。
- 同架构且安装了上述开发包时，guest staging 可直接编译服务。HAP staging 从 `runtime/frontend/arkts/DesktopIme.ets` 安装共享系统输入法接入源码。

## 验收

- 两款应用先用默认设置聚焦可编辑文本框，确认系统键盘保持收起。开启「自动拉起输入法」后复验以下场景。关闭开关后再次聚焦文本框，确认键盘保持收起，并检查重启应用后设置仍生效。
- Ulix 在 Pad 上从桌面启动 Debian 终端。终端自动获得焦点后，检查系统键盘是否出现，并提交一次「系统输入法」。点桌面空白处检查键盘收起。用 Tab 在支持 XIM 的对话框中切换焦点，检查文本框与按钮之间的输入法状态。
- WineTong 从应用库启动记事本。检查正文获得焦点后自动显示键盘，打开菜单或关闭窗口后收起，回到正文后可继续输入中文。检查点击空白桌面时保持键盘收起。
- 两款应用都要验证切换中英文、取消未选词的拼音，以及收起键盘后切换到新编辑焦点时再次弹出。真机测试使用包含同版本 guest 服务的磁盘。现有已创建磁盘的 guest 服务迁移待实现。

构建同架构的服务后，可以在 Xvfb 上复验 XIM 协议。测试覆盖主动推送、失焦、空闲和重连、焦点变化后丢弃旧编辑、拒绝控制字符和无效 UTF-8、精确提交及退格，以及可选控件焦点来源的连接和断开。

```sh
cc -O2 graphics/guest/x11-ime/tests/client.c -lX11 -o /tmp/uml-ime-client
python3 graphics/guest/x11-ime/tests/check.py /path/to/uml-x11-ime /tmp/uml-ime-client
```
