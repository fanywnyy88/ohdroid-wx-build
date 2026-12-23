# Mesa 26.1.6 X11 linear image patch

适用版本为 Mesa 26.1.6，源码提交
`ffa422e53d59a4938b38abd5c3fc319555da31dd`。补丁在 DRI3 打开的设备 FD 与
Vulkan 报告的 DRM 设备之间核对主次设备号，识别同一个平台 Virtio-GPU；X11
服务器没有提供显式 modifier 时，只有 DRI3 已取得同一设备、Venus 确认可导出
所请求的线性图像、尺寸和层数满足限制，才使用原生线性图像路径。跨设备 PRIME
复制和已有显式 modifier 路径保持不变。

## 重放

固定源码归档为 `mesa-26.1.6.tar.xz`，SHA-256
`5296b88a0f1e012e2cb9ada150a2bbadf728ca81e5a4fb2ab43c83a4d2158606`。在
Mesa 26.1.6 源码根目录执行：

```sh
patch -p1 < graphics/guest/venus/mesa-26.1.6/x11-linear.patch
```

这是 Linux ARM64 guest 的 X11/Venus 驱动补丁，验收范围是 Ulix Xorg 的
glamor/DRI3 线性图像呈现。Ubuntu AMD64 的 Mesa 26.0.8 兼容链继续由
`graphics/guest/venus/sources.tsv` 和 `prepare-source.sh` 维护，两者的版本锁、
构建参数和验收范围分开，不共用补丁。
