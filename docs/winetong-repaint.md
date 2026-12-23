# WineTong 拖窗黑块和残影定位

WineTong 在 HarmonyOS arm64 平板上通过 Weston/XWayland 显示 Wine 虚拟桌面。拖动重叠窗口时会出现两类图像异常：后窗刚露出的区域先变黑，以及纯色桌面上留下前窗的旧像素。窗口位置回跳是另一个独立问题。本文记录当前结论和复测方法，历史实验过程见 Git 提交历史。

## 黑块与残影

两个现象都来自 X server 处理窗口移动时的背景填充。

- Wine 的 X11 驱动创建普通窗口时指定黑色背景。前窗移开后，X server 用黑色填充后窗的暴露区域；如果后窗进程还没重绘，用户先看到黑块。暂停后窗进程时，三组环境（原生笔记本、构建机、平板）的取样区都是 15,360 个纯黑像素；把后窗的 X 背景改成紫色，同一步读回变成紫色。放行后，后窗进程通过 MIT-SHM 上传恢复内容。
- Wine 创建虚拟桌面时没有指定 X 背景，桌面背景为 None。前窗移开时，`miPaintWindow` 直接返回，暴露区域保留前窗的旧像素。暂停 Explorer 时同样可复现；把桌面背景设为紫色，区域立即变紫，恢复 Explorer 后由 `PolyFillRectangle` 重绘。
- Wine 10 和 Wine 11 都会出现这两类现象。Wine 11 的 `expose_window_surface` 条件只解释当时 Xvfb 复现中的提交差异，不能解释平板现象。

## 位置回跳

快速拖动时，X11 窗口几何和 ConfigureNotify 事件会出现最多约 182 像素的反向移动，同时指针仍在向右移动。该项与背景填充独立。Wine 11 实验补丁曾按根坐标换算排队事件中的指针位置，修正后快慢双向轨迹不再出现反向跳步；该补丁没有进入产品。

## 已验证的缓解

在同一个 Wine 虚拟桌面中，对桌面的直接子窗口开启 X Composite 自动重定向，X server 会保留被遮挡窗口的内容。只开启这一项，后窗新增近黑像素从约 1,000–1,800 降到 0；桌面仍可能留下旧像素。

再为虚拟桌面设置实测的纯色背景，前窗移开后由 X server 回填背景，纯色桌面的旧像素归零。两项同时开启时，六条轨迹的全部已露出像素与参考图一致。图片壁纸、背景切换、产品侧集成和连续拖动仍需单独验证。

## 复测方法

构建机和平板使用同一份 amd64 探针。平板上的产品会话需要 640×480 桌面、两个仓库的 PE 测试窗口和默认纯色背景。

```bash
cc -O2 winetong/tests/x11-move-order.c -o x11-move-order -lX11 -lXtst -lXRes
./x11-move-order "$desktop_xid" "$pe32plus_xid" "$pe32_xid"
```

`x11-move-order` 用 X RECORD 配对移动请求、Expose 和绘制请求，用 XRes 找到窗口所属进程，输出 `MOVE_NATURAL`、`MOVE_WIRE` 和 `MOVE_RESULT`。判定像素来源使用 `preInk`、`black`、`ink`、`tagColor` 和 `last`。

`x11-exposed-region --compare-repaint` 按固定轨迹采样暴露区域，并可在三轮中依次申请 X Composite 自动重定向、设置桌面背景色和显式把背景设为 None。`x11-drag.py --duration 0.3` 用 XTest 复测快慢拖动。诊断完成后重启产品会话即可清除测试窗口属性。

## 产品待办

- 在 `wine-session` 或控制服务中为虚拟桌面的直接子窗口启用 X Composite 自动重定向，并处理图片壁纸和背景色。
- 位置回跳需要把 Wine 11 的指针坐标修正以可维护的方式带入产品，或确认上游版本已包含对应行为。
- 补齐连续拖动、窗口遮挡后露出、窗口恢复和前后台切换的产品验收。
