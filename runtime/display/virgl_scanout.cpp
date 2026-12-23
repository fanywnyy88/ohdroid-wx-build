// SPDX-License-Identifier: GPL-2.0-or-later
#include "virgl_scanout.hpp"

#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <hilog/log.h>
#include <native_buffer/buffer_common.h>
#include <native_window/external_window.h>
#include <virgl_hw.h>

#include <utility>

namespace uml::ohos {
namespace {

bool eglFailure(const char *operation)
{
    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirglScanout", "%{public}s error=0x%{public}x",
        operation, eglGetError());
    return false;
}

// Preserve vrend's cached context and both drawable bindings.
struct RendererBinding {
    EGLContext context = eglGetCurrentContext();
    EGLSurface draw = eglGetCurrentSurface(EGL_DRAW);
    EGLSurface read = eglGetCurrentSurface(EGL_READ);

    bool restore(EGLDisplay display) const
    {
        return eglMakeCurrent(display, draw, read, context) || eglFailure("restore_renderer");
    }
};

} // namespace

uml::platform::UniqueDescriptor captureGlFence(EGLDisplay display, bool asynchronous)
{
    if (asynchronous) {
        const auto create = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(eglGetProcAddress("eglCreateSyncKHR"));
        const auto destroy = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(eglGetProcAddress("eglDestroySyncKHR"));
        const auto duplicate = reinterpret_cast<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(
            eglGetProcAddress("eglDupNativeFenceFDANDROID"));
        if (create && destroy && duplicate) {
            const EGLSyncKHR fence = create(display, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
            if (fence != EGL_NO_SYNC_KHR) {
                glFlush();
                uml::platform::UniqueDescriptor fd(duplicate(display, fence));
                destroy(display, fence);
                if (fd.get() >= 0)
                    return fd;
            }
        }
    }
    glFinish();
    return {};
}

bool waitGlFence(EGLDisplay display, uml::platform::UniqueDescriptor fence)
{
    if (fence.get() < 0)
        return true;
    const auto create = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(eglGetProcAddress("eglCreateSyncKHR"));
    const auto destroy = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(eglGetProcAddress("eglDestroySyncKHR"));
    const auto wait = reinterpret_cast<PFNEGLWAITSYNCKHRPROC>(eglGetProcAddress("eglWaitSyncKHR"));
    if (!create || !destroy || !wait)
        return false;
    const EGLint attributes[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fence.get(), EGL_NONE};
    const EGLSyncKHR sync = create(display, EGL_SYNC_NATIVE_FENCE_ANDROID, attributes);
    if (sync == EGL_NO_SYNC_KHR)
        return eglFailure("import_read_fence");
    (void)fence.release();
    const bool queued = wait(display, sync, 0) == EGL_TRUE;
    destroy(display, sync);
    return queued || eglFailure("wait_read_fence");
}

VirglScanout::~VirglScanout()
{
    reset();
}

void VirglScanout::detachWindow() noexcept
{
    if (surface_ != EGL_NO_SURFACE)
        eglDestroySurface(display_, surface_);
    if (window_)
        OH_NativeWindow_DestroyNativeWindow(window_);
    surface_ = EGL_NO_SURFACE;
    window_ = nullptr;
    surfaceId_ = 0;
}

void VirglScanout::reset() noexcept
{
    discard();
    if (context_ != EGL_NO_CONTEXT) {
        const RendererBinding renderer;
        if (eglMakeCurrent(display_, offscreen_, offscreen_, context_)) {
            glDeleteTextures(1, &storedTexture_);
            if (rotationProgram_)
                glDeleteProgram(rotationProgram_);
            if (rotationVao_)
                glDeleteVertexArrays(1, &rotationVao_);
            if (rotationBuffer_)
                glDeleteBuffers(1, &rotationBuffer_);
            renderer.restore(display_);
        }
        eglDestroyContext(display_, context_);
        eglDestroySurface(display_, offscreen_);
    }
    display_ = EGL_NO_DISPLAY;
    context_ = EGL_NO_CONTEXT;
    offscreen_ = EGL_NO_SURFACE;
    sourceFramebuffer_ = 0;
    storedFramebuffer_ = 0;
    storedTexture_ = 0;
    rotationProgram_ = 0;
    rotationVao_ = 0;
    rotationBuffer_ = 0;
    rotationSampler_ = -1;
    rotation_ = 0;
}

void VirglScanout::discard() noexcept
{
    stored_ = {};
    detachWindow();
}

bool VirglScanout::initialize(EGLDisplay display, EGLContext share)
{
    const EGLint config[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE
    };
    const EGLint context[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLint pbuffer[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(display, config, &config_, 1, &count) || !count)
        return eglFailure("choose_config");
    context_ = eglCreateContext(display, config_, share, context);
    if (context_ == EGL_NO_CONTEXT)
        return eglFailure("create_context");
    offscreen_ = eglCreatePbufferSurface(display, config_, pbuffer);
    if (offscreen_ == EGL_NO_SURFACE) {
        eglFailure("create_pbuffer");
        eglDestroyContext(display, context_);
        context_ = EGL_NO_CONTEXT;
        return false;
    }
    display_ = display;
    return true;
}

bool VirglScanout::attachWindow(std::uint64_t id, int width, int height)
{
    detachWindow();
    if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(id, &window_) || !window_)
        return false;
    EGLint visual = 0;
    if (!eglGetConfigAttrib(display_, config_, EGL_NATIVE_VISUAL_ID, &visual)) {
        detachWindow();
        return eglFailure("query_native_visual");
    }
    const int format = visual == NATIVEBUFFER_PIXEL_FMT_BGRA_8888
        ? NATIVEBUFFER_PIXEL_FMT_BGRA_8888 : NATIVEBUFFER_PIXEL_FMT_RGBA_8888;
    if (OH_NativeWindow_NativeWindowHandleOpt(window_, SET_BUFFER_GEOMETRY, width, height) ||
        OH_NativeWindow_NativeWindowHandleOpt(window_, SET_FORMAT, format)) {
        detachWindow();
        return false;
    }
    surface_ = eglCreateWindowSurface(display_, config_, reinterpret_cast<EGLNativeWindowType>(window_), nullptr);
    if (surface_ == EGL_NO_SURFACE) {
        detachWindow();
        return eglFailure("create_window_surface");
    }
    surfaceId_ = id;
    width_ = width;
    height_ = height;
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirglScanout",
        "window_ready id=%{public}llu size=%{public}dx%{public}d visual=%{public}d format=%{public}d",
        static_cast<unsigned long long>(id), width, height, visual, format);
    return true;
}

bool VirglScanout::bindWindow(std::uint64_t id, int width, int height)
{
    if ((surfaceId_ != id || width_ != width || height_ != height) && !attachWindow(id, width, height))
        return false;
    if (!eglMakeCurrent(display_, surface_, surface_, context_)) {
        eglFailure("bind_window");
        detachWindow();
        return false;
    }
    return true;
}

bool VirglScanout::storeFrame(const virgl_renderer_resource_info &source, uml::gpu::protocol::GpuRectangle area)
{
    if (!sourceFramebuffer_) {
        glGenFramebuffers(1, &sourceFramebuffer_);
        glGenFramebuffers(1, &storedFramebuffer_);
        glGenTextures(1, &storedTexture_);
    }
    if (stored_.width != area.width || stored_.height != area.height) {
        glBindTexture(GL_TEXTURE_2D, storedTexture_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, area.width, area.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, sourceFramebuffer_);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source.tex_id, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, storedFramebuffer_);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, storedTexture_, 0);
    const GLenum attachError = glGetError();
    const GLenum readStatus = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER);
    const GLenum drawStatus = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    GLenum blitError = GL_NO_ERROR;
    if (readStatus == GL_FRAMEBUFFER_COMPLETE && drawStatus == GL_FRAMEBUFFER_COMPLETE) {
        // Store the scanout in GL's bottom-up coordinate system.
        const bool top = source.flags & VIRGL_RESOURCE_Y_0_TOP;
        const GLint y = top ? source.height - area.y - area.height : area.y + area.height;
        const GLint endY = top ? source.height - area.y : area.y;
        glBlitFramebuffer(area.x, y, area.x + area.width, endY,
            0, 0, area.width, area.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        blitError = glGetError();
        stored_ = {0, 0, area.width, area.height};
    }
    // Detach from the framebuffer that owns the attachment, not whatever is
    // bound at this point.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, sourceFramebuffer_);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    const GLenum detachError = glGetError();
    const GLenum error = blitError != GL_NO_ERROR ? blitError : detachError;
    if (readStatus != GL_FRAMEBUFFER_COMPLETE || drawStatus != GL_FRAMEBUFFER_COMPLETE ||
        attachError != GL_NO_ERROR || blitError != GL_NO_ERROR || detachError != GL_NO_ERROR) {
        glFinish();
        stored_ = {};
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirglScanout",
            "store_frame read=0x%{public}x draw=0x%{public}x error=0x%{public}x attach=0x%{public}x "
            "blit=0x%{public}x detach=0x%{public}x source=%{public}ux%{public}u area=%{public}ux%{public}u",
            readStatus, drawStatus, error, attachError, blitError, detachError,
            source.width, source.height, area.width, area.height);
        return false;
    }
    return true;
}

bool VirglScanout::presentStoredFrame()
{
    GLint width = 0, height = 0;
    if (!eglQuerySurface(display_, surface_, EGL_WIDTH, &width) ||
        !eglQuerySurface(display_, surface_, EGL_HEIGHT, &height) || width <= 0 || height <= 0)
        return eglFailure("query_window_size");
    if (rotation_ == 0) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, storedFramebuffer_);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, stored_.width, stored_.height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    } else if (!drawRotatedFrame(width, height)) {
        return false;
    }
    if (const GLenum error = glGetError(); error != GL_NO_ERROR) {
        // The window's default framebuffer is what the surface allocated; a
        // rotated phone window hands back a buffer whose width and height
        // are swapped against the geometry set above, and the blit refuses it.
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirglScanout",
            "present_frame error=0x%{public}x window=%{public}dx%{public}d stored=%{public}ux%{public}u turn=%{public}u",
            error, width, height, stored_.width, stored_.height, rotation_);
        return false;
    }
    return eglSwapBuffers(display_, surface_) || eglFailure("swap_window");
}

// The stored frame is the guest scanout: its logical image already turned
// clockwise by the guest display rotation. Sampling it through texture
// coordinates turned by the same amount, the other way, yields the logical
// image the window surface takes. Vertices run bottom-left, bottom-right,
// top-left, top-right; GL texture v=0 is the stored bottom row.
bool VirglScanout::drawRotatedFrame(int width, int height)
{
    if (!rotationProgram_ && !ensureRotationProgram())
        return false;
    static constexpr float positions[4][2] = {
        {-1.0f, -1.0f}, {1.0f, -1.0f}, {-1.0f, 1.0f}, {1.0f, 1.0f}};
    static constexpr float texture[4][4][2] = {
        {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}},
        {{1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 0.0f}, {0.0f, 1.0f}},
        {{1.0f, 1.0f}, {0.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}},
        {{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}},
    };
    float vertices[16];
    // The guest turned the logical image clockwise by rotation_ to scan it
    // out; turn it back before the window takes the logical image.
    const unsigned turn = (4 - rotation_) & 3;
    for (int i = 0; i < 4; ++i) {
        vertices[i * 4] = positions[i][0];
        vertices[i * 4 + 1] = positions[i][1];
        vertices[i * 4 + 2] = texture[turn][i][0];
        vertices[i * 4 + 3] = texture[turn][i][1];
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(rotationProgram_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, storedTexture_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUniform1i(rotationSampler_, 0);
    glBindVertexArray(rotationVao_);
    glBindBuffer(GL_ARRAY_BUFFER, rotationBuffer_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vertices), vertices);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindVertexArray(0);
    glUseProgram(0);
    return true;
}

bool VirglScanout::ensureRotationProgram()
{
    static constexpr char vertexSource[] =
        "#version 300 es\n"
        "layout(location = 0) in vec2 aPos;\n"
        "layout(location = 1) in vec2 aTex;\n"
        "out vec2 vTex;\n"
        "void main() { vTex = aTex; gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    static constexpr char fragmentSource[] =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec2 vTex;\n"
        "uniform sampler2D uTex;\n"
        "out vec4 color;\n"
        "void main() { color = texture(uTex, vTex); }\n";
    const auto compile = [](GLenum type, const char *source) -> GLuint {
        const GLuint shader = glCreateShader(type);
        if (!shader)
            return 0;
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint compiled = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            GLchar log[512]{};
            glGetShaderInfoLog(shader, static_cast<GLsizei>(sizeof(log) - 1), nullptr, log);
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirglScanout",
                "rotation shader type=%{public}u error=%{public}s", type, log);
            glDeleteShader(shader);
            return 0;
        }
        return shader;
    };
    const GLuint vertex = compile(GL_VERTEX_SHADER, vertexSource);
    const GLuint fragment = vertex ? compile(GL_FRAGMENT_SHADER, fragmentSource) : 0;
    if (!vertex || !fragment) {
        if (vertex)
            glDeleteShader(vertex);
        if (fragment)
            glDeleteShader(fragment);
        return false;
    }
    rotationProgram_ = glCreateProgram();
    glAttachShader(rotationProgram_, vertex);
    glAttachShader(rotationProgram_, fragment);
    glLinkProgram(rotationProgram_);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked = 0;
    glGetProgramiv(rotationProgram_, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLchar log[512]{};
        glGetProgramInfoLog(rotationProgram_, static_cast<GLsizei>(sizeof(log) - 1), nullptr, log);
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirglScanout",
            "rotation program link error=%{public}s", log);
        glDeleteProgram(rotationProgram_);
        rotationProgram_ = 0;
        return false;
    }
    rotationSampler_ = glGetUniformLocation(rotationProgram_, "uTex");
    glGenVertexArrays(1, &rotationVao_);
    glGenBuffers(1, &rotationBuffer_);
    glBindVertexArray(rotationVao_);
    glBindBuffer(GL_ARRAY_BUFFER, rotationBuffer_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(float) * 16, nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<const void *>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
        reinterpret_cast<const void *>(2 * sizeof(float)));
    glBindVertexArray(0);
    return true;
}

uml::gpu::protocol::GpuRectangle VirglScanout::replay(std::uint64_t surfaceId)
{
    if (!stored_.width || !surfaceId)
        return {};
    const RendererBinding renderer;
    auto extent = stored_;
    if (rotation_ & 1)
        std::swap(extent.width, extent.height);
    if (!bindWindow(surfaceId, extent.width, extent.height))
        return {};
    const bool presented = presentStoredFrame();
    const bool restored = renderer.restore(display_);
    if (!presented || !restored) {
        detachWindow();
        return {};
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirglScanout", "replay id=%{public}llu size=%{public}ux%{public}u",
        static_cast<unsigned long long>(surfaceId), stored_.width, stored_.height);
    return stored_;
}

VirglScanout::Result VirglScanout::present(EGLDisplay display, EGLContext share, std::uint64_t surfaceId,
    const virgl_renderer_resource_info &source, uml::gpu::protocol::GpuRectangle area,
    uml::platform::UniqueDescriptor *completed)
{
    // vrend submits the guest's draws to its own context. The copy below reads
    // the same resource from this presenter's context, and shared objects are
    // not ordered across contexts. Finish the guest's work first: otherwise a
    // first paint can copy before its late draws (glyphs, freshly mapped
    // window contents) complete, and no new flush follows to repair it.
    if (eglGetCurrentContext() != EGL_NO_CONTEXT)
        glFinish();
    if (context_ == EGL_NO_CONTEXT && !initialize(display, share))
        return Result::Failed;
    const RendererBinding renderer;
    auto extent = area;
    if (rotation_ & 1)
        std::swap(extent.width, extent.height);
    const bool windowBound = surfaceId && bindWindow(surfaceId, extent.width, extent.height);
    if (!windowBound && !eglMakeCurrent(display_, offscreen_, offscreen_, context_)) {
        eglFailure("bind_pbuffer");
        return Result::Failed;
    }
    Result result = Result::Failed;
    if (storeFrame(source, area)) {
        // Once this copy completes the guest may reuse its source. Presentation
        // and replay use only the worker-owned texture.
        auto fence = captureGlFence(display_, completed != nullptr);
        if (completed)
            *completed = std::move(fence);
        result = windowBound && presentStoredFrame() ? Result::Presented : Result::Stored;
    }
    if (!renderer.restore(display_))
        return Result::Failed;
    if (windowBound && result == Result::Stored)
        detachWindow();
    return result;
}

} // namespace uml::ohos
