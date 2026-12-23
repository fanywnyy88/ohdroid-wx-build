// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <gbm.h>
#include <xf86drm.h>
#include <virtgpu_drm.h>
#include "virgl_hw.h"
#include "virgl_protocol.h"
#include "../gpu-probe/kms_scanout.h"

#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { Tile = 8, UniformBlocks = 12, DrawFrames = 16 };
static uint8_t rendered[Tile][Tile][4];

static void require(bool condition, const char *stage)
{
    if (!condition) {
        fprintf(stderr, "UML_VIRGL_GUEST_ERROR stage=%s\n", stage);
        exit(EXIT_FAILURE);
    }
}

static GLuint shader(GLenum kind, const GLchar *const *source, GLsizei count)
{
    GLuint id = glCreateShader(kind);
    glShaderSource(id, count, source, NULL);
    glCompileShader(id);
    GLint compiled;
    glGetShaderiv(id, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char error[256];
        glGetShaderInfoLog(id, sizeof(error), NULL, error);
        fprintf(stderr, "UML_VIRGL_SHADER_ERROR %s\n", error);
    }
    require(compiled, "compile-shader");
    return id;
}

static int submit(int fd, uint32_t handle, const uint32_t *words, uint32_t size)
{
    struct drm_virtgpu_execbuffer submit = {.size = size, .command = (uintptr_t)words,
        .num_bo_handles = 1, .bo_handles = (uintptr_t)&handle,
        .flags = VIRTGPU_EXECBUF_FENCE_FD_OUT, .fence_fd = -1};
    require(!drmIoctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &submit) &&
        submit.fence_fd >= 0, "async-submit");
    return submit.fence_fd;
}

static void wait_fence(int fd)
{
    struct pollfd pending = {.fd = fd, .events = POLLIN};
    require(poll(&pending, 1, 5000) == 1 && (pending.revents & POLLIN), "async-wait");
    close(fd);
}

struct clear_target {
    int fd;
    uint32_t handle;
    volatile uint8_t *pixels;
};

static struct clear_target create_target(void)
{
    enum { Texture2d = 2, Surface = 1 };
    const uint32_t format = VIRGL_FORMAT_R8G8B8A8_UNORM;
    const int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    require(fd >= 0, "async-open-node");
    struct drm_virtgpu_resource_create resource = {.target = Texture2d, .format = format,
        .bind = VIRGL_BIND_RENDER_TARGET, .width = Tile, .height = Tile, .depth = 1,
        .array_size = 1, .size = sizeof(rendered), .stride = Tile * 4};
    require(!drmIoctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, &resource), "async-create-resource");
    struct drm_virtgpu_map map = {.handle = resource.bo_handle};
    require(!drmIoctl(fd, DRM_IOCTL_VIRTGPU_MAP, &map), "async-map-ioctl");
    volatile uint8_t *pixels = mmap(NULL, sizeof(rendered), PROT_READ, MAP_SHARED, fd, map.offset);
    require(pixels != MAP_FAILED, "async-map");
    const uint32_t setup[] = {
        VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, VIRGL_OBJ_SURFACE_SIZE),
        Surface, resource.res_handle, format, 0, 0,
        VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0, VIRGL_SET_FRAMEBUFFER_STATE_SIZE(1)),
        1, 0, Surface
    };
    wait_fence(submit(fd, resource.bo_handle, setup, sizeof(setup)));
    return (struct clear_target){fd, resource.bo_handle, pixels};
}

static uint32_t float_word(float channel)
{
    uint32_t word;
    memcpy(&word, &channel, sizeof(word));
    return word;
}

static void render_async(void)
{
    enum { Contexts = 4, Frames = 16, ClearColor0 = 4 };
    struct clear_target targets[Contexts];
    for (unsigned i = 0; i < Contexts; ++i)
        targets[i] = create_target();

    for (unsigned frame = 0; frame < Frames; ++frame) {
        int fences[Contexts];
        uint8_t expected[Contexts][4];
        for (unsigned i = 0; i < Contexts; ++i) {
            expected[i][0] = 17 * frame;
            expected[i][1] = 85 * i;
            expected[i][2] = 255 - 17 * frame;
            expected[i][3] = 255;
            const uint32_t clear[] = {
                VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0, VIRGL_OBJ_CLEAR_SIZE), ClearColor0,
                float_word(expected[i][0] / 255.0f), float_word(expected[i][1] / 255.0f),
                float_word(expected[i][2] / 255.0f), float_word(1.0f), 0, 0, 0
            };
            fences[i] = submit(targets[i].fd, targets[i].handle, clear, sizeof(clear));
        }
        for (unsigned i = 0; i < Contexts; ++i) {
            const struct clear_target t = targets[i];
            wait_fence(fences[i]);
            struct drm_virtgpu_3d_transfer_from_host from = {
                .bo_handle = t.handle, .box = {.w = Tile, .h = Tile, .d = 1}};
            require(!drmIoctl(t.fd, DRM_IOCTL_VIRTGPU_TRANSFER_FROM_HOST, &from), "async-readback");
            struct drm_virtgpu_3d_wait wait = {.handle = t.handle};
            require(!drmIoctl(t.fd, DRM_IOCTL_VIRTGPU_WAIT, &wait), "async-readback-wait");
            for (size_t j = 0; j < sizeof(rendered); ++j)
                require(t.pixels[j] == expected[i][j % 4], "async-readback-pixels");
        }
    }

    for (unsigned i = 0; i < Contexts; ++i) {
        munmap((void *)targets[i].pixels, sizeof(rendered));
        close(targets[i].fd);
    }
    printf("UML_VIRGL_ASYNC_FRAMES=%u contexts=%u\n", Frames * Contexts, Contexts);
}

#define COLOR_BLOCK(index) "layout(std140) uniform Block" #index " { vec4 u" #index "; };\n"
static const char uniform_blocks[] =
    COLOR_BLOCK(0) COLOR_BLOCK(1) COLOR_BLOCK(2) COLOR_BLOCK(3)
    COLOR_BLOCK(4) COLOR_BLOCK(5) COLOR_BLOCK(6) COLOR_BLOCK(7)
    COLOR_BLOCK(8) COLOR_BLOCK(9) COLOR_BLOCK(10) COLOR_BLOCK(11)
    "vec4 combine(){ return u0+u1+u2+u3+u4+u5+u6+u7+u8+u9+u10+u11; }\n";
#undef COLOR_BLOCK

static GLuint draw_program(bool desktop, GLuint buffers[UniformBlocks])
{
    const char *version = desktop ?
        "#version 120\n#extension GL_ARB_uniform_buffer_object : require\n" :
        "#version 300 es\nprecision highp float;\n";
    const char *vertex_source[] = {version, uniform_blocks,
        desktop ?
        "attribute vec2 position;\nvoid main(){ gl_Position=vec4(position + combine().xy, 0.0, 1.0); }" :
        "void main(){ vec2 v=vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);"
        "gl_Position=vec4(v * 2.0 - 1.0 + combine().xy, 0.0, 1.0); }"};
    const char *fragment_source[] = {version, uniform_blocks, desktop ? "#define pixel gl_FragColor\n" : "out vec4 pixel;\n",
        "void main(){ bool left=gl_FragCoord.x<4.0; bool top=gl_FragCoord.y>=4.0;"
        "bool even=combine().w>0.5;"
        "pixel=vec4((left==top)!=even?1.0:0.0, left?0.0:1.0, top?0.0:1.0, 1.0); }"};
    const GLuint vertex = shader(GL_VERTEX_SHADER, vertex_source, 3);
    const GLuint fragment = shader(GL_FRAGMENT_SHADER, fragment_source, 4);
    GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char error[256];
        glGetProgramInfoLog(program, sizeof(error), NULL, error);
        fprintf(stderr, "UML_VIRGL_PROGRAM_ERROR %s\n", error);
    }
    require(linked, "link-shader");
    GLint blocks = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &blocks);
    require(blocks == UniformBlocks, "active-uniform-blocks");
    glGenBuffers(UniformBlocks, buffers);
    for (unsigned index = 0; index < UniformBlocks; ++index) {
        char name[24];
        snprintf(name, sizeof(name), "Block%u", index);
        const GLuint slot = glGetUniformBlockIndex(program, name);
        require(slot != GL_INVALID_INDEX, "uniform-block");
        const GLfloat zero[4] = {0};
        glBindBuffer(GL_UNIFORM_BUFFER, buffers[index]);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(zero), zero, GL_DYNAMIC_DRAW);
        glBindBufferBase(GL_UNIFORM_BUFFER, index, buffers[index]);
        glUniformBlockBinding(program, slot, index);
    }
    require(glGetError() == GL_NO_ERROR, "uniform-block-bindings");
    return program;
}

typedef void (*BeginConditionalRender)(GLuint query, GLenum mode);
typedef void (*EndConditionalRender)(void);

static void expect_pixel(const uint8_t color[4], const char *stage)
{
    uint8_t pixel[4];
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    require(glGetError() == GL_NO_ERROR && !memcmp(pixel, color, sizeof(pixel)), stage);
}

static void test_conditional_render(GLuint target)
{
    enum {
        SamplesPassed = 0x8914, QueryWait = 0x8e13, QueryNoWait = 0x8e14,
        QueryByRegionWait = 0x8e15, QueryByRegionNoWait = 0x8e16, QueryWaitInverted = 0x8e17,
    };
    const BeginConditionalRender begin = (BeginConditionalRender)eglGetProcAddress("glBeginConditionalRender");
    const EndConditionalRender end = (EndConditionalRender)eglGetProcAddress("glEndConditionalRender");
    require(begin && end, "conditional-entry-points");
    const uint8_t red[] = {255, 0, 0, 255}, green[] = {0, 255, 0, 255}, blue[] = {0, 0, 255, 255};
    const GLfloat clear[] = {0, 1, 0, 1};

    GLuint queries[2];
    glGenQueries(2, queries);
    for (unsigned i = 0; i < 2; ++i) {
        glBeginQuery(SamplesPassed, queries[i]);
        if (i)
            glDrawArrays(GL_TRIANGLES, 0, 3);
        glEndQuery(SamplesPassed);
    }
    glFinish();
    for (unsigned i = 0; i < 2; ++i) {
        GLuint result = 0;
        glGetQueryObjectuiv(queries[i], GL_QUERY_RESULT, &result);
        const GLenum error = glGetError();
        printf("UML_VIRGL_GUEST_CONDITIONAL_QUERY visible=%u result=%u error=0x%x\n", i, result, error);
        require(error == GL_NO_ERROR && (result != 0) == (i != 0), "conditional-query-result");
    }

    GLuint source, texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, Tile, Tile, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &source);
    glBindFramebuffer(GL_FRAMEBUFFER, source);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "conditional-blit-source");
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, target);

    const GLenum modes[] = {QueryWait, QueryNoWait, QueryByRegionWait, QueryByRegionNoWait};
    for (unsigned mode = 0; mode < sizeof(modes) / sizeof(modes[0]); ++mode) {
        for (unsigned pass = 0; pass < 2; ++pass) {
            glClearColor(1, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            begin(queries[pass], modes[mode]);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            end();
            expect_pixel(pass ? blue : red, "conditional-draw");

            glClear(GL_COLOR_BUFFER_BIT);
            begin(queries[pass], modes[mode]);
            glClearBufferfv(GL_COLOR, 0, clear);
            end();
            expect_pixel(pass ? green : red, "conditional-clear");

            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
            begin(queries[pass], modes[mode]);
            glBlitFramebuffer(0, 0, Tile, Tile, 0, 0, Tile, Tile, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            end();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, target);
            expect_pixel(pass ? green : red, "conditional-blit");
        }
    }

    GLint n_extensions = 0;
    bool inverted = false;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n_extensions);
    for (GLint index = 0; index < n_extensions; ++index) {
        const char *name = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)index);
        inverted |= name && !strcmp(name, "GL_ARB_conditional_render_inverted");
    }
    if (inverted) {
        glClear(GL_COLOR_BUFFER_BIT);
        begin(queries[0], QueryWaitInverted);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        end();
        expect_pixel(blue, "conditional-inverted");
    }

    /* Reuse the same query and consume each result without a CPU read or fence. */
    for (int pass = 1; pass >= 0; --pass) {
        glBeginQuery(SamplesPassed, queries[0]);
        if (pass)
            glDrawArrays(GL_TRIANGLES, 0, 3);
        glEndQuery(SamplesPassed);
        glClear(GL_COLOR_BUFFER_BIT);
        begin(queries[0], QueryWait);
        glClearBufferfv(GL_COLOR, 0, clear);
        end();
        expect_pixel(pass ? green : red, "conditional-fresh-wait");
    }

    glClear(GL_COLOR_BUFFER_BIT);
    begin(queries[0], QueryWait);
    glDeleteQueries(1, &queries[0]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    end();
    expect_pixel(red, "conditional-deleted-query");
    glDeleteQueries(1, &queries[1]);
    glDeleteFramebuffers(1, &source);
    glDeleteTextures(1, &texture);
    printf("UML_VIRGL_GUEST_CONDITIONAL=pass modes=4 inverted=%u fresh_wait=2 delete_bound=1\n", (unsigned)inverted);
}

static void render(bool desktop, bool conditional)
{
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    require(fd >= 0, "open-render-node");
    uint64_t feature = 0;
    struct drm_virtgpu_getparam param = {.param = VIRTGPU_PARAM_3D_FEATURES, .value = (uintptr_t)&feature};
    require(!drmIoctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &param) && feature, "virgl-feature");

    struct gbm_device *gbm = gbm_create_device(fd);
    require(gbm, "gbm-create");
    EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL);
    require(display != EGL_NO_DISPLAY && eglInitialize(display, NULL, NULL), "egl-init");
    require(eglBindAPI(desktop ? EGL_OPENGL_API : EGL_OPENGL_ES_API), "egl-bind-api");
    const EGLint attributes[] = {
        EGL_CONTEXT_MAJOR_VERSION, desktop && !conditional ? 2 : 3,
        EGL_CONTEXT_MINOR_VERSION, desktop && !conditional ? 1 : 0, EGL_NONE
    };
    EGLContext context = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes);
    require(context != EGL_NO_CONTEXT, "egl-create-context");
    require(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context), "egl-make-current");

    const char *renderer = (const char *)glGetString(GL_RENDERER);
    printf("UML_VIRGL_GUEST_API=%s version=%s\n", desktop ? "gl" : "gles", (const char *)glGetString(GL_VERSION));
    printf("UML_VIRGL_GUEST_RENDERER=%s\n", renderer ? renderer : "none");
    require(renderer && strstr(renderer, "virgl"), "guest-driver");

    GLuint texture, framebuffer, vao;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, Tile, Tile, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer");

    GLuint buffers[UniformBlocks];
    const GLuint program = draw_program(desktop, buffers);
    GLuint vertices = 0;
    if (desktop) {
        const GLfloat triangle[] = {-1, -1, 3, -1, -1, 3};
        const GLint position = glGetAttribLocation(program, "position");
        require(position >= 0, "position-attribute");
        glGenBuffers(1, &vertices);
        glBindBuffer(GL_ARRAY_BUFFER, vertices);
        glBufferData(GL_ARRAY_BUFFER, sizeof(triangle), triangle, GL_STATIC_DRAW);
        glEnableVertexAttribArray((GLuint)position);
        glVertexAttribPointer((GLuint)position, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    }
    glUseProgram(program);
    glViewport(0, 0, Tile, Tile);
    if (conditional)
        test_conditional_render(framebuffer);
    for (unsigned frame = 0; frame < DrawFrames; ++frame) {
        const bool even = frame % 2 == 0;
        const GLfloat change[4] = {0, 0, 0, even ? 1.0f : 0.0f};
        glBindBuffer(GL_UNIFORM_BUFFER, buffers[UniformBlocks - 1]);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(change), change);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        require(fence, "fence-create");
        const GLenum wait = glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, 3000000000ULL);
        require(wait == GL_ALREADY_SIGNALED || wait == GL_CONDITION_SATISFIED, "fence-wait");
        glDeleteSync(fence);
        glReadPixels(0, 0, Tile, Tile, GL_RGBA, GL_UNSIGNED_BYTE, rendered);
        require(glGetError() == GL_NO_ERROR, "readback");
        for (unsigned y = 0; y < Tile; ++y) {
            for (unsigned x = 0; x < Tile; ++x) {
                const bool left = x < Tile / 2, top = y >= Tile / 2;
                const uint8_t pixel[] = {(left == top) != even ? 255 : 0, left ? 0 : 255, top ? 0 : 255, 255};
                require(!memcmp(rendered[y][x], pixel, sizeof(pixel)), "color");
            }
        }
    }
    puts("UML_VIRGL_GUEST_SHADER_FENCE_PIXELS=pass");
    printf("UML_VIRGL_GUEST_UBO_FRAMES=%u blocks=%u api=%s\n", DrawFrames, UniformBlocks, desktop ? "gl" : "gles");
    glDeleteBuffers(UniformBlocks, buffers);
    glDeleteBuffers(1, &vertices);
    glDeleteProgram(program);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &texture);
    glDeleteVertexArrays(1, &vao);
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context);
    eglTerminate(display);
    gbm_device_destroy(gbm);
    close(fd);
}


int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const bool offscreen = argc >= 2 && !strcmp(argv[1], "--offscreen");
    if (offscreen) {
        ++argv;
        --argc;
    }
    const bool conditional = argc == 2 && !strcmp(argv[1], "--gl-conditional");
    const bool desktop = conditional || (argc == 2 && !strcmp(argv[1], "--gl"));
    require(argc == 1 || desktop, "arguments");
    render_async();
    render(desktop, conditional);
    if (offscreen)
        return EXIT_SUCCESS;
    (void)kms_present_rgba(&rendered[0][0][0], Tile, Tile, true);
    puts("UML_VIRGL_GUEST_SCANOUT=640x480");
    for (;;)
        pause();
}
