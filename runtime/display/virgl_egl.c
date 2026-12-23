// SPDX-License-Identifier: GPL-2.0-or-later
#include "virgl_egl.h"

#include <EGL/eglext.h>

bool uml_virgl_egl_init(struct uml_virgl_egl *egl, EGLDisplay display, bool gles)
{
    *egl = (struct uml_virgl_egl){.display = display, .api = gles ? EGL_OPENGL_ES_API : EGL_OPENGL_API};
    const EGLint config_attributes[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
        gles ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_BIT, EGL_NONE
    };
    const EGLint surface_attributes[] = {EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE};
    EGLint count = 0;
    if (eglBindAPI(egl->api) && eglChooseConfig(display, config_attributes, &egl->config, 1, &count) && count)
        egl->surface = eglCreatePbufferSurface(display, egl->config, surface_attributes);
    return egl->surface != EGL_NO_SURFACE;
}

void uml_virgl_egl_destroy(struct uml_virgl_egl *egl)
{
    if (egl->surface != EGL_NO_SURFACE)
        eglDestroySurface(egl->display, egl->surface);
    egl->surface = EGL_NO_SURFACE;
}

virgl_renderer_gl_context uml_virgl_egl_create_context(struct uml_virgl_egl *egl,
    const struct virgl_renderer_gl_ctx_param *parameters)
{
    const EGLint attributes[] = {
        EGL_CONTEXT_MAJOR_VERSION, parameters->major_ver,
        EGL_CONTEXT_MINOR_VERSION, parameters->minor_ver, EGL_NONE
    };
    if (!eglBindAPI(egl->api))
        return EGL_NO_CONTEXT;
    EGLContext context = eglCreateContext(egl->display, egl->config,
        parameters->shared ? egl->root : EGL_NO_CONTEXT, attributes);
    if (context != EGL_NO_CONTEXT && !parameters->shared)
        egl->root = context;
    return context;
}

void uml_virgl_egl_destroy_context(struct uml_virgl_egl *egl, virgl_renderer_gl_context context)
{
    if (eglGetCurrentContext() == context)
        eglMakeCurrent(egl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(egl->display, context);
    if (context == egl->root)
        egl->root = EGL_NO_CONTEXT;
}

int uml_virgl_egl_make_current(struct uml_virgl_egl *egl, virgl_renderer_gl_context context)
{
    EGLSurface surface = context != EGL_NO_CONTEXT ? egl->surface : EGL_NO_SURFACE;
    return eglMakeCurrent(egl->display, surface, surface, context) ? 0 : -1;
}
