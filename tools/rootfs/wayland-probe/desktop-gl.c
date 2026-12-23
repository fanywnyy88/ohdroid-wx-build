// SPDX-License-Identifier: GPL-2.0-or-later
#include "window.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <wayland-egl.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { Width = 640, Height = 480, Frames = 120 };
#ifdef UML_WAYLAND_SOAK_FRAMES
enum { MixedFrames = UML_WAYLAND_SOAK_FRAMES, ProgressFrames = 600 };
#else
enum { MixedFrames = 600, ProgressFrames = Frames };
#endif

static void require(bool condition, const char *step)
{
    if (!condition) {
        fprintf(stderr, "UML_WAYLAND_GL_ERROR stage=%s egl=0x%x\n", step, eglGetError());
        exit(EXIT_FAILURE);
    }
}

int main(int argc, char **argv)
{
    const bool windowed = argc == 4 && !strcmp(argv[1], "--windowed");
    if (argc != 1 && !windowed)
        return EXIT_FAILURE;
    int width = Width, height = Height;
    char suffix;
    if (windowed && (sscanf(argv[3], "%dx%d%c", &width, &height, &suffix) != 2 || width < 2 || height < 2))
        return EXIT_FAILURE;
    const unsigned limit = windowed ? MixedFrames : Frames;
    struct wl_display *display = wl_display_connect(NULL);
    require(display != NULL, "connect");
    struct wl_surface *surface = create_wayland_window(display, "UML Desktop OpenGL", !windowed);
    require(surface != NULL, "xdg-window");
    struct wl_egl_window *window = wl_egl_window_create(surface, width, height);
    require(window != NULL, "wayland-egl-window");

    EGLDisplay egl = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, display, NULL);
    require(egl != EGL_NO_DISPLAY && eglInitialize(egl, NULL, NULL), "initialize");
    require(eglBindAPI(EGL_OPENGL_API), "bind-desktop-gl");
    const EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE
    };
    EGLConfig config;
    EGLint count;
    require(eglChooseConfig(egl, config_attrs, &config, 1, &count) && count, "egl-config");
    const EGLint context_attrs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
    EGLContext context = eglCreateContext(egl, config, EGL_NO_CONTEXT, context_attrs);
    require(context != EGL_NO_CONTEXT, "egl-desktop-context");
    EGLSurface target = eglCreatePlatformWindowSurface(egl, config, window, NULL);
    require(target != EGL_NO_SURFACE && eglMakeCurrent(egl, target, target, context), "egl-window");
    require(eglSwapInterval(egl, 1), "swap-interval");

    // EGL's current client API selects desktop GL dispatch.
    const GLubyte *(*get_string)(GLenum) = (void *)eglGetProcAddress("glGetString");
    GLenum (*get_error)(void) = (void *)eglGetProcAddress("glGetError");
    void (*enable)(GLenum) = (void *)eglGetProcAddress("glEnable");
    void (*scissor)(GLint, GLint, GLsizei, GLsizei) = (void *)eglGetProcAddress("glScissor");
    void (*clear_color)(GLfloat, GLfloat, GLfloat, GLfloat) = (void *)eglGetProcAddress("glClearColor");
    void (*clear)(GLbitfield) = (void *)eglGetProcAddress("glClear");
    require(get_string && get_error && enable && scissor && clear_color && clear, "desktop-gl-dispatch");
    const char *version = (const char *)get_string(GL_VERSION);
    const char *renderer = (const char *)get_string(GL_RENDERER);
    require(version && renderer && strstr(renderer, "virgl") && !strstr(version, "OpenGL ES"), "desktop-gl-renderer");
    printf("UML_WAYLAND_GL_RENDERER=%s version=%s\n", renderer, version);
    fflush(stdout);

    const GLfloat colors[][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}};
    enable(GL_SCISSOR_TEST);
    for (unsigned frame = 0; frame < limit; ++frame) {
        for (unsigned corner = 0; corner < 4; ++corner) {
            const GLfloat *color = colors[(corner + frame + 1) % 4];
            scissor((corner % 2) * width / 2, (1 - corner / 2) * height / 2, width / 2, height / 2);
            clear_color(color[0], color[1], color[2], 1);
            clear(GL_COLOR_BUFFER_BIT);
        }
        require(get_error() == GL_NO_ERROR, "gl-clear");
        require(eglSwapBuffers(egl, target), "egl-swap");
        if (windowed && frame == 0) {
            require(wl_display_roundtrip(display) >= 0, "commit-first-frame");
            FILE *ready = fopen(argv[2], "w");
            require(ready && fclose(ready) == 0, "notify-first-frame");
        }
        if (windowed && (frame + 1) % ProgressFrames == 0) {
            printf("UML_WAYLAND_GL_PROGRESS=%u\n", frame + 1);
            fflush(stdout);
        }
    }
    printf("UML_WAYLAND_GL_FRAMES=%u extent=%dx%d\n", limit, width, height);
    fflush(stdout);
    dispatch_wayland_window(display);

    eglMakeCurrent(egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(egl, target);
    eglDestroyContext(egl, context);
    eglTerminate(egl);
    wl_egl_window_destroy(window);
    wl_display_disconnect(display);
    return EXIT_SUCCESS;
}
