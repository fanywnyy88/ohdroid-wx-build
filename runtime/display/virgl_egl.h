// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <EGL/egl.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

#include <virglrenderer.h>

struct uml_virgl_egl {
    EGLDisplay display;
    EGLenum api;
    EGLSurface surface;
    EGLConfig config;
    EGLContext root;
};

bool uml_virgl_egl_init(struct uml_virgl_egl *egl, EGLDisplay display, bool gles);
void uml_virgl_egl_destroy(struct uml_virgl_egl *egl);
virgl_renderer_gl_context uml_virgl_egl_create_context(struct uml_virgl_egl *egl,
    const struct virgl_renderer_gl_ctx_param *parameters);
void uml_virgl_egl_destroy_context(struct uml_virgl_egl *egl, virgl_renderer_gl_context context);
int uml_virgl_egl_make_current(struct uml_virgl_egl *egl, virgl_renderer_gl_context context);

#ifdef __cplusplus
}
#endif
