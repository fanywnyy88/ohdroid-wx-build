// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <wchar.h>

enum { EDIT_TEXT = 1, SAVE_TEXT = 2, OPEN_OTHER_ARCH = 3 };
static wchar_t save_path[MAX_PATH];

static BOOL open_save_path(void)
{
    const wchar_t name[] = L"\\WineTongDesktopProbe.txt";
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", save_path, MAX_PATH);
    if (!length || length >= MAX_PATH - ARRAYSIZE(name))
        return FALSE;
    lstrcatW(save_path, name);
    return TRUE;
}

static void restore_text(HWND edit)
{
    const HANDLE file = CreateFileW(save_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return;
    wchar_t text[256] = {0};
    DWORD bytes = 0;
    if (ReadFile(file, text, sizeof(text) - sizeof(text[0]), &bytes, NULL) &&
        bytes % sizeof(text[0]) == 0)
        SetWindowTextW(edit, text);
    CloseHandle(file);
}

static BOOL save_text(HWND edit)
{
    const HANDLE file = CreateFileW(save_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    wchar_t text[256];
    const DWORD size = (DWORD)GetWindowTextW(edit, text, ARRAYSIZE(text)) * sizeof(text[0]);
    DWORD written = 0;
    const BOOL saved = WriteFile(file, text, size, &written, NULL) && written == size && FlushFileBuffers(file);
    CloseHandle(file);
    return saved;
}

static BOOL open_other_arch(BOOL verify)
{
#ifdef _WIN64
    const wchar_t name[] = L"desktop-probe-i686.exe";
#else
    const wchar_t name[] = L"desktop-probe-x86_64.exe";
#endif
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path))
        return FALSE;
    wchar_t *filename = wcsrchr(path, L'\\');
    if (!filename || (size_t)(filename + 1 - path) + ARRAYSIZE(name) > ARRAYSIZE(path))
        return FALSE;
    lstrcpyW(filename + 1, name);

    wchar_t command_line[MAX_PATH + 16];
    if (verify && swprintf(command_line, ARRAYSIZE(command_line), L"\"%ls\" --verify", path) < 0)
        return FALSE;
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process;
    if (!CreateProcessW(path, verify ? command_line : NULL, NULL, NULL, FALSE, 0, NULL, NULL,
                        &startup, &process))
        return FALSE;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return TRUE;
}

static void verify_io(HWND window)
{
    const wchar_t expected[] = L"WineTong interoperability check";
    HWND edit = GetDlgItem(window, EDIT_TEXT);
#ifdef _WIN64
    SetWindowTextW(edit, expected);
    if (!save_text(edit) || !open_other_arch(TRUE))
        return;
    const wchar_t flag[] = L"C:\\ProgramData\\WineTong\\winetong-probe-pe32plus.ok";
#else
    wchar_t text[ARRAYSIZE(expected)];
    if (GetWindowTextW(edit, text, ARRAYSIZE(text)) != ARRAYSIZE(expected) - 1 ||
        wcscmp(text, expected) != 0 || !save_text(edit))
        return;
    const wchar_t flag[] = L"C:\\ProgramData\\WineTong\\winetong-probe-pe32.ok";
#endif
    HANDLE file = CreateFileW(flag, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
        SetWindowTextW(GetDlgItem(window, SAVE_TEXT), L"Saved");
    }
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_CREATE: {
        const CREATESTRUCTW *create = (const CREATESTRUCTW *)lparam;
        HWND edit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
                                   18, 20, 300, 28, window, (HMENU)(INT_PTR)EDIT_TEXT,
                                   create->hInstance, NULL);
        HWND save = CreateWindowW(L"BUTTON", L"Save", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                   18, 60, 100, 30, window, (HMENU)(INT_PTR)SAVE_TEXT,
                                   create->hInstance, NULL);
        HWND other = CreateWindowW(L"BUTTON", L"Open other bitness", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                   132, 60, 186, 30, window, (HMENU)(INT_PTR)OPEN_OTHER_ARCH,
                                   create->hInstance, NULL);
        if (!edit || !save || !other)
            return -1;
        SendMessageW(edit, EM_LIMITTEXT, 255, 0);
        restore_text(edit);
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wparam) != BN_CLICKED)
            break;
        if (LOWORD(wparam) == SAVE_TEXT) {
            HWND save = GetDlgItem(window, SAVE_TEXT);
            SetWindowTextW(save, save_text(GetDlgItem(window, EDIT_TEXT)) ? L"Saved" : L"Save failed");
            return 0;
        }
        if (LOWORD(wparam) == OPEN_OTHER_ARCH) {
            HWND other = GetDlgItem(window, OPEN_OTHER_ARCH);
            SetWindowTextW(other, open_other_arch(FALSE) ? L"Open other bitness" : L"Could not open");
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    (void)previous;
    const BOOL verify = wcscmp(command, L"--verify") == 0;
    if (!open_save_path())
        return 1;
    const WNDCLASSW wc = {
        .lpfnWndProc = window_proc,
        .hInstance = instance,
        .hCursor = LoadCursorW(NULL, IDC_ARROW),
        .hbrBackground = (HBRUSH)(COLOR_WINDOW + 1),
        .lpszClassName = L"WineTongDesktopProbe",
    };
    if (!RegisterClassW(&wc))
        return 1;
#ifdef _WIN64
    const wchar_t *title = L"WineTong PE32+ desktop probe";
    const int verify_y = 40;
#else
    const wchar_t *title = L"WineTong PE32 desktop probe";
    const int verify_y = 240;
#endif
    HWND window = CreateWindowW(wc.lpszClassName, title, WS_OVERLAPPEDWINDOW,
                                verify ? 40 : CW_USEDEFAULT, verify ? verify_y : CW_USEDEFAULT,
                                385, 160, NULL, NULL, instance, NULL);
    if (!window)
        return 1;
    ShowWindow(window, show);
    if (verify)
        verify_io(window);
    MSG message;
    int result;
    while ((result = GetMessageW(&message, NULL, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return result < 0 ? 1 : (int)message.wParam;
}
