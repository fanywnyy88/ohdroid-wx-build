// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../tools/rootfs/gpu-probe/win32-window.h"
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(BOOL condition, const char *stage)
{
    if (!condition) {
        fprintf(stderr, "WINETONG_WGL_ERROR stage=%s winerr=%lu\n", stage, GetLastError());
        exit(EXIT_FAILURE);
    }
}

int main(void)
{
    enum { Width = 640, Height = 480, Frames = 480 };
    setvbuf(stdout, NULL, _IONBF, 0);
    HWND window = create_win32_window(L"WineTong WGL probe", Width, Height);
    check(window != NULL, "create-window");
    HDC dc = GetDC(window);
    check(dc != NULL, "get-window-dc");
    const PIXELFORMATDESCRIPTOR request = {.nSize = sizeof(request), .nVersion = 1,
        .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, .iPixelType = PFD_TYPE_RGBA,
        .cColorBits = 24, .iLayerType = PFD_MAIN_PLANE};
    const int format = ChoosePixelFormat(dc, &request);
    check(format > 0 && SetPixelFormat(dc, format, &request), "set-pixel-format");
    HGLRC context = wglCreateContext(dc);
    check(context && wglMakeCurrent(dc, context), "make-current");
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    printf("WINETONG_WGL_DEVICE bits=%zu renderer=%s version=%s\n", 8 * sizeof(void *),
        renderer ? renderer : "-", version ? version : "-");
    check(renderer && strstr(renderer, "virgl"), "virgl-renderer");

    glViewport(0, 0, Width, Height);
    glClearColor(0.06f, 0.08f, 0.11f, 1.0f);
    for (unsigned frame = 0; frame < Frames; ++frame) {
        check(dispatch_win32_window(), "window-closed");
        glClear(GL_COLOR_BUFFER_BIT);
        glLoadIdentity();
        glRotatef(frame * 2.0f, 0.0f, 0.0f, 1.0f);
        glBegin(GL_TRIANGLES);
        glColor3f(1.0f, 0.1f, 0.1f);
        glVertex2f(0.0f, 0.74f);
        glColor3f(0.2f, 1.0f, 0.2f);
        glVertex2f(-0.55f, -0.46f);
        glColor3f(0.2f, 0.4f, 1.0f);
        glVertex2f(0.55f, -0.46f);
        glEnd();
        check(glGetError() == GL_NO_ERROR && SwapBuffers(dc), "present-frame");
        Sleep(25);
    }
    glFinish();
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    printf("WINETONG_WGL_FRAMES=%u\n", (unsigned)Frames);
    return EXIT_SUCCESS;
}
