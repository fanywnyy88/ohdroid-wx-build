// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "platform/descriptor.hpp"
#include "protocol.hpp"

#include <EGL/egl.h>
#include <virglrenderer.h>

struct NativeWindow;

namespace uml::ohos {

uml::platform::UniqueDescriptor captureGlFence(EGLDisplay display, bool asynchronous);
bool waitGlFence(EGLDisplay display, uml::platform::UniqueDescriptor fence);

// The Virtio worker owns this EGL context and the window producer. KMS waits
// for the guest producer before submitting a framebuffer to this presenter.
class VirglScanout final {
public:
    enum class Result { Failed, Stored, Presented };

    VirglScanout() = default;
    ~VirglScanout();
    VirglScanout(const VirglScanout &) = delete;
    VirglScanout &operator=(const VirglScanout &) = delete;

    void reset() noexcept;
    void detachWindow() noexcept;
    void discard() noexcept;
    // Quarter turns the guest display turned its logical image clockwise into
    // the scanout. Presentation turns the scanout back before the window
    // receives the logical image.
    void setRotation(std::uint32_t rotation) noexcept { rotation_ = rotation & 3; }
    uml::gpu::protocol::GpuRectangle replay(std::uint64_t surfaceId);
    Result present(EGLDisplay display, EGLContext share, std::uint64_t surfaceId,
        const virgl_renderer_resource_info &source, uml::gpu::protocol::GpuRectangle area,
        uml::platform::UniqueDescriptor *completed);

private:
    bool initialize(EGLDisplay display, EGLContext share);
    bool attachWindow(std::uint64_t id, int width, int height);
    bool bindWindow(std::uint64_t id, int width, int height);
    bool storeFrame(const virgl_renderer_resource_info &source, uml::gpu::protocol::GpuRectangle area);
    bool presentStoredFrame();
    bool ensureRotationProgram();
    bool drawRotatedFrame(int width, int height);

    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLConfig config_ = nullptr;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface offscreen_ = EGL_NO_SURFACE;
    EGLSurface surface_ = EGL_NO_SURFACE;
    NativeWindow *window_ = nullptr;
    std::uint64_t surfaceId_ = 0;
    int width_ = 0;
    int height_ = 0;
    unsigned sourceFramebuffer_ = 0;
    unsigned storedFramebuffer_ = 0;
    unsigned storedTexture_ = 0;
    unsigned rotationProgram_ = 0;
    unsigned rotationVao_ = 0;
    unsigned rotationBuffer_ = 0;
    int rotationSampler_ = -1;
    std::uint32_t rotation_ = 0;
    uml::gpu::protocol::GpuRectangle stored_{};
};

} // namespace uml::ohos
