// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_gpu_buffer.hpp"

#include <native_window/external_window.h>

namespace uml::ohos {

NativeGpuBuffer::NativeGpuBuffer(NativeReference native, std::unique_ptr<GpuBufferBacking> backing) noexcept
    : native_(std::move(native)), backing_(std::move(backing))
{
}

std::unique_ptr<NativeGpuBuffer> NativeGpuBuffer::allocate(const char *cacheDir,
    const OH_NativeBuffer_Config &config, std::size_t length)
{
    auto nativeConfig = config;
    return bind(cacheDir, {OH_NativeBuffer_Alloc(&nativeConfig), OH_NativeBuffer_Unreference}, length);
}

std::unique_ptr<NativeGpuBuffer> NativeGpuBuffer::import(const char *cacheDir,
    OH_NativeBuffer *native, std::size_t length)
{
    if (!native || OH_NativeBuffer_Reference(native) != 0)
        return {};
    return bind(cacheDir, {native, OH_NativeBuffer_Unreference}, length);
}

std::unique_ptr<NativeGpuBuffer> NativeGpuBuffer::bind(const char *cacheDir, NativeReference native,
    std::size_t length)
{
    if (!native)
        return {};
    const std::unique_ptr<OHNativeWindowBuffer, decltype(&OH_NativeWindow_DestroyNativeWindowBuffer)> window(
        OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer(native.get()),
        OH_NativeWindow_DestroyNativeWindowBuffer);
    const auto *handle = window ? OH_NativeWindow_GetBufferHandleFromNative(window.get()) : nullptr;
    if (!handle || handle->size <= 0 || length > static_cast<std::size_t>(handle->size))
        return {};
    auto backing = GpuBufferBacking::import(cacheDir, handle->fd, length);
    if (!backing)
        return {};
    return std::unique_ptr<NativeGpuBuffer>(new NativeGpuBuffer(std::move(native), std::move(backing)));
}

} // namespace uml::ohos
