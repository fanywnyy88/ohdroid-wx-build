// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static LRESULT CALLBACK probe_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_DESTROY)
        PostQuitMessage(0);
    return DefWindowProcW(window, message, wparam, lparam);
}

static HWND create_win32_window(const wchar_t *title, int width, int height)
{
    const HINSTANCE module = GetModuleHandleW(NULL);
    const WNDCLASSW window_class = {.style = CS_OWNDC, .lpfnWndProc = probe_window_proc,
        .hInstance = module, .lpszClassName = L"UmlGpuProbe", .hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512))};
    if (!RegisterClassW(&window_class))
        return NULL;
    const DWORD style = WS_CAPTION | WS_SYSMENU | WS_VISIBLE;
    RECT rect = {0, 0, width, height};
    if (!AdjustWindowRect(&rect, style, FALSE))
        return NULL;
    return CreateWindowExW(0, window_class.lpszClassName, title, style, 90, 120,
        rect.right - rect.left, rect.bottom - rect.top, NULL, NULL, module, NULL);
}

static BOOL dispatch_win32_window(void)
{
    MSG message;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT)
            return FALSE;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return TRUE;
}
