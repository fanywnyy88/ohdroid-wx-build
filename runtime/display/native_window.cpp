// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_window.hpp"

#include <hilog/log.h>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace uml::ohos {
namespace {

int WaitFence(int fd)
{
    if (fd < 0)
        return 0;
    pollfd event{fd, POLLIN, 0};
    const int result = poll(&event, 1, 100);
    const int error = result > 0 && (event.revents & POLLIN) ? 0 :
        (result < 0 ? errno : (result == 0 ? ETIMEDOUT : EIO));
    close(fd);
    return error;
}

int FillAndFlush(OHNativeWindow *window, int width, int height, const std::uint32_t *pixels,
    int sourceWidth, int sourceHeight)
{
    OHNativeWindowBuffer *buffer = nullptr;
    int fence = -1;
    if (OH_NativeWindow_NativeWindowRequestBuffer(window, &buffer, &fence) != 0)
        return EIO;
    const int waitError = WaitFence(fence);
    const BufferHandle *handle = OH_NativeWindow_GetBufferHandleFromNative(buffer);
    OH_NativeBuffer *nativeBuffer = nullptr;
    void *mapping = nullptr;
    // A rotated phone surface hands back the window buffer in the panel's
    // natural orientation, transposed against the geometry the caller set.
    // Fill what the surface allocated; the guest scanout matches it.
    const int bufferWidth = handle ? handle->width : 0;
    const int bufferHeight = handle ? handle->height : 0;
    const auto lastByte = handle && handle->stride > 0 && bufferWidth > 0 && bufferHeight > 0 ?
        static_cast<std::int64_t>(bufferHeight - 1) * handle->stride + bufferWidth * 4 : 0;
    const bool bgra = handle && handle->format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888;
    const bool rgba = handle && handle->format == NATIVEBUFFER_PIXEL_FMT_RGBA_8888;
    if (waitError || !handle || bufferWidth <= 0 || bufferHeight <= 0 ||
        bufferWidth > 8192 || bufferHeight > 8192 ||
        handle->stride < bufferWidth * 4 || handle->stride % 4 ||
        lastByte > handle->size || (!bgra && !rgba) ||
        OH_NativeBuffer_FromNativeWindowBuffer(buffer, &nativeBuffer) != 0 ||
        OH_NativeBuffer_Map(nativeBuffer, &mapping) != 0) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLDisplay",
            "cpu_frame rejected wait=%{public}d buffer=%{public}dx%{public}d stride=%{public}d size=%{public}d fmt=%{public}d target=%{public}dx%{public}d source=%{public}dx%{public}d",
            waitError, bufferWidth, bufferHeight,
            handle ? handle->stride : 0, handle ? handle->size : 0,
            handle ? handle->format : -1, width, height, sourceWidth, sourceHeight);
        OH_NativeWindow_NativeWindowAbortBuffer(window, buffer);
        return waitError ? waitError : EIO;
    }

    const int targetHeight = std::min(bufferHeight, bufferWidth * sourceHeight / sourceWidth);
    const int targetWidth = std::min(bufferWidth, bufferHeight * sourceWidth / sourceHeight);
    const int left = (bufferWidth - targetWidth) / 2;
    const int top = (bufferHeight - targetHeight) / 2;
    // The fullscreen software desktop is copied 1:1; skip the per-pixel
    // division on that path.
    const bool oneToOne = targetWidth == sourceWidth && targetHeight == sourceHeight;
    for (int y = 0; y < bufferHeight; ++y) {
        auto *row = reinterpret_cast<std::uint32_t *>(static_cast<char *>(mapping) + y * handle->stride);
        std::fill_n(row, bufferWidth, 0xff18202c);
        if (y < top || y >= top + targetHeight)
            continue;
        const int sourceY = (y - top) * sourceHeight / targetHeight;
        const std::uint32_t *source = pixels + sourceY * sourceWidth;
        if (oneToOne && bgra) {
            std::memcpy(row + left, source, static_cast<std::size_t>(sourceWidth) * 4);
            continue;
        }
        for (int x = 0; x < targetWidth; ++x) {
            const int sourceX = oneToOne ? x : x * sourceWidth / targetWidth;
            const std::uint32_t pixel = source[sourceX];
            // The worker's CPU scanout is BGRA. An RGBA surface needs the
            // red and blue channels swapped.
            row[left + x] = bgra ? pixel :
                (pixel & 0xff00ff00u) | ((pixel & 0x00ff0000u) >> 16) | ((pixel & 0x000000ffu) << 16);
        }
    }
    const int unmap = OH_NativeBuffer_Unmap(nativeBuffer);
    Region region{nullptr, 0};
    if (unmap != 0 || OH_NativeWindow_NativeWindowFlushBuffer(window, buffer, -1, region) != 0) {
        OH_NativeWindow_NativeWindowAbortBuffer(window, buffer);
        return EIO;
    }
    if (bufferWidth != width || bufferHeight != height) {
        static std::uint32_t reports = 0;
        if (++reports <= 4 || (reports & 255) == 0)
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLDisplay",
                "cpu_frame natural buffer=%{public}dx%{public}d requested=%{public}dx%{public}d source=%{public}dx%{public}d",
                bufferWidth, bufferHeight, width, height, sourceWidth, sourceHeight);
    }
    return 0;
}

} // namespace

int PresentCpuFrame(std::uint64_t surfaceId, int width, int height,
    const std::uint32_t *pixels, int sourceWidth, int sourceHeight)
{
    if (!surfaceId || width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
        !pixels || sourceWidth <= 0 || sourceHeight <= 0 || sourceWidth > 8192 || sourceHeight > 8192)
        return EINVAL;
    OHNativeWindow *window = nullptr;
    int error = OH_NativeWindow_CreateNativeWindowFromSurfaceId(surfaceId, &window);
    if (error != 0 || !window)
        return ENODEV;
    constexpr std::uint64_t usage = NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA;
    const int geometryResult = OH_NativeWindow_NativeWindowHandleOpt(window, SET_BUFFER_GEOMETRY, width, height);
    const int formatResult = OH_NativeWindow_NativeWindowHandleOpt(window, SET_FORMAT,
        NATIVEBUFFER_PIXEL_FMT_BGRA_8888);
    const int usageResult = OH_NativeWindow_NativeWindowHandleOpt(window, SET_USAGE, usage);
    if (geometryResult != 0 || usageResult != 0) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLDisplay",
            "cpu_frame options geometry=%{public}d format=%{public}d usage=%{public}d target=%{public}dx%{public}d",
            geometryResult, formatResult, usageResult, width, height);
        error = EIO;
    } else {
        // An XComponent surface may keep its own pixel format; FillAndFlush
        // accepts both BGRA and RGBA and converts the channels when needed.
        if (formatResult != 0)
            OH_LOG_Print(LOG_APP, LOG_WARN, 0, "UMLDisplay",
                "cpu_frame keeps surface format result=%{public}d", formatResult);
        error = FillAndFlush(window, width, height, pixels, sourceWidth, sourceHeight);
    }
    OH_NativeWindow_DestroyNativeWindow(window);
    return error;
}

} // namespace uml::ohos
