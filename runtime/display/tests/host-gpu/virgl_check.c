// SPDX-License-Identifier: GPL-2.0-or-later
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <hilog/log.h>
#include <sys/uio.h>
#include <time.h>

#include <string.h>

#include "virgl_hw.h"
#include "virgl_protocol.h"
#include "display/virgl_egl.h"

#define GPU_LOG(...) OH_LOG_Print(LOG_APP, LOG_INFO, 0x0000, "UmlHostGpu", __VA_ARGS__)

int uml_virgl_check(EGLDisplay display, bool gles);

struct renderer {
    struct uml_virgl_egl egl;
    uint64_t fence;
};

static virgl_renderer_gl_context create_context(void *opaque, int scanout,
    struct virgl_renderer_gl_ctx_param *parameters)
{
    (void)scanout;
    return uml_virgl_egl_create_context(&((struct renderer *)opaque)->egl, parameters);
}

static void destroy_context(void *opaque, virgl_renderer_gl_context context)
{
    uml_virgl_egl_destroy_context(&((struct renderer *)opaque)->egl, context);
}

static int make_current(void *opaque, int scanout, virgl_renderer_gl_context context)
{
    (void)scanout;
    return uml_virgl_egl_make_current(&((struct renderer *)opaque)->egl, context);
}

static void write_context_fence(void *opaque, uint32_t context, uint32_t ring, uint64_t fence)
{
    if (context == 1 && ring == 0)
        ((struct renderer *)opaque)->fence = fence;
}

static void log_renderer(enum virgl_log_level_flags level, const char *message, void *opaque)
{
    (void)level;
    (void)opaque;
    GPU_LOG("VIRGL driver=%{public}s", message);
}

static bool wait_for_fence(struct renderer *renderer, uint64_t expected)
{
    const struct timespec delay = {.tv_nsec = 1000000};
    if (virgl_renderer_context_create_fence(1, 0, 0, expected))
        return false;
    for (unsigned i = 0; i < 1000; ++i) {
        virgl_renderer_poll();
        if (renderer->fence == expected)
            return true;
        nanosleep(&delay, NULL);
    }
    return false;
}

static uint32_t color_word(float value)
{
    uint32_t word;
    memcpy(&word, &value, sizeof(word));
    return word;
}

static unsigned check_frames(struct renderer *renderer)
{
    enum { context = 1, resource = 1, surface = 1, texture_2d = 2, clear_color0 = 4, side = 8 };
    const uint32_t format = VIRGL_FORMAT_R8G8B8A8_UNORM;
    uint8_t pixels[side * side * 4];
    struct iovec backing = {.iov_base = pixels, .iov_len = sizeof(pixels)};
    struct virgl_renderer_resource_create_args args = {
        .handle = resource, .target = texture_2d, .format = format, .bind = VIRGL_BIND_RENDER_TARGET,
        .width = side, .height = side, .depth = 1, .array_size = 1
    };
    if (virgl_renderer_context_create(context, 5, "probe") ||
        virgl_renderer_resource_create(&args, &backing, 1)) {
        GPU_LOG("VIRGL resource_or_context_create_failed");
        return 0;
    }
    virgl_renderer_ctx_attach_resource(context, resource);
    uint32_t setup[] = {
        VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, VIRGL_OBJ_SURFACE_SIZE),
        surface, resource, format, 0, 0,
        VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0, VIRGL_SET_FRAMEBUFFER_STATE_SIZE(1)),
        1, 0, surface
    };
    unsigned frames = 0;
    if (virgl_renderer_submit_cmd(setup, context, sizeof(setup) / sizeof(setup[0])))
        goto end;

    for (; frames < 16; ++frames) {
        const uint8_t expected[] = {(uint8_t)(17 * frames), (uint8_t)(255 - 17 * frames), 97, 255};
        uint32_t clear[] = {
            VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0, VIRGL_OBJ_CLEAR_SIZE), clear_color0,
            color_word(expected[0] / 255.0f), color_word(expected[1] / 255.0f),
            color_word(expected[2] / 255.0f), color_word(1.0f), 0, 0, 0
        };
        if (virgl_renderer_submit_cmd(clear, context, sizeof(clear) / sizeof(clear[0])) ||
            !wait_for_fence(renderer, frames + 1)) {
            GPU_LOG("VIRGL submit_or_fence_failed frame=%{public}u", frames);
            break;
        }
        memset(pixels, 0, sizeof(pixels));
        struct virgl_box box = {.w = side, .h = side, .d = 1};
        if (virgl_renderer_transfer_read_iov(resource, context, 0, side * 4, 0, &box, 0, &backing, 1)) {
            GPU_LOG("VIRGL readback_failed frame=%{public}u", frames);
            break;
        }
        for (size_t offset = 0; offset < sizeof(pixels); offset += sizeof(expected)) {
            if (memcmp(&pixels[offset], expected, sizeof(expected))) {
                GPU_LOG("VIRGL unexpected_pixel frame=%{public}u rgba=%{public}u,%{public}u,%{public}u,%{public}u",
                    frames, pixels[offset], pixels[offset + 1], pixels[offset + 2], pixels[offset + 3]);
                goto end;
            }
        }
    }
end:
    virgl_renderer_context_destroy(context);
    virgl_renderer_resource_unref(resource);
    return frames;
}

int uml_virgl_check(EGLDisplay display, bool gles)
{
    struct renderer renderer = {0};
    const char *api = gles ? "GLES" : "GL";
    unsigned frames = 0;
    if (uml_virgl_egl_init(&renderer.egl, display, gles)) {
        struct virgl_renderer_callbacks callbacks = {
            .version = 3, .create_gl_context = create_context, .destroy_gl_context = destroy_context,
            .make_current = make_current, .write_context_fence = write_context_fence
        };
        virgl_set_log_callback(log_renderer, NULL, NULL);
        int result = virgl_renderer_init(&renderer, gles ? VIRGL_RENDERER_USE_GLES : 0, &callbacks);
        GPU_LOG("VIRGL api=%{public}s init=%{public}d", api, result);
        if (!result) {
            uint32_t version, size;
            virgl_renderer_get_cap_set(2, &version, &size);
            GPU_LOG("VIRGL capset2 version=%{public}u size=%{public}u", version, size);
            frames = check_frames(&renderer);
            virgl_renderer_cleanup(&renderer);
        }
        virgl_set_log_callback(NULL, NULL, NULL);
        uml_virgl_egl_destroy(&renderer.egl);
    } else {
        GPU_LOG("VIRGL no_egl_surface error=0x%{public}x", eglGetError());
    }
    GPU_LOG("VIRGL_FENCED_READBACK_FRAMES=%{public}u api=%{public}s", frames, api);
    return frames == 16 ? 0 : 1;
}
