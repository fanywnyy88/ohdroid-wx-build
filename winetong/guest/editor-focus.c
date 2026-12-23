// SPDX-License-Identifier: GPL-2.0-or-later
#include <winsock2.h>
#include <windows.h>
#include <stdlib.h>
#include <wchar.h>

static SOCKET stream = INVALID_SOCKET;
static HWND active_editor;
static unsigned short port;
static BOOL menu_open;
static UINT_PTR menu_timer;

#define MENU_FLAGS (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)

static HWND editor_for(const GUITHREADINFO *info)
{
    WCHAR name[64];
    HWND focus = info->hwndFocus;
    if (!focus || (info->flags & (MENU_FLAGS | GUI_INMOVESIZE)) ||
        !IsWindowVisible(focus) || !IsWindowEnabled(focus) ||
        !GetClassNameW(focus, name, sizeof(name) / sizeof(name[0])))
        return NULL;

    // Known editable Win32 controls. Wine's XIM focus covers the enclosing
    // window and can stay set when a control, menu or desktop has no editor.
    if (_wcsicmp(name, L"Edit") && _wcsnicmp(name, L"RichEdit", 8))
        return NULL;
    return GetWindowLongW(focus, GWL_STYLE) & ES_READONLY ? NULL : focus;
}

static void publish(HWND editor)
{
    if (stream == INVALID_SOCKET) {
        SOCKET fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd == INVALID_SOCKET)
            return;
        struct sockaddr_in addr = {
            .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        };
        u_long nonblocking = 1;
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) ||
            ioctlsocket(fd, FIONBIO, &nonblocking)) {
            closesocket(fd);
            return;
        }
        stream = fd;
    } else if (active_editor == editor) {
        return;
    }

    const char focused = editor != NULL;
    if (send(stream, &focused, 1, 0) != 1) {
        closesocket(stream);
        stream = INVALID_SOCKET;
    }
    active_editor = editor;
}

static void refresh_editor(void)
{
    GUITHREADINFO info = { .cbSize = sizeof(info) };
    BOOL known = GetGUIThreadInfo(0, &info);
    if (menu_open && known && (info.flags & MENU_FLAGS)) {
        publish(NULL);
        return;
    }
    menu_open = FALSE;
    if (menu_timer) {
        KillTimer(NULL, menu_timer);
        menu_timer = 0;
    }
    publish(known ? editor_for(&info) : NULL);
}

static void CALLBACK menu_check(HWND window, UINT message, UINT_PTR timer, DWORD time)
{
    (void)window;
    (void)message;
    (void)time;
    if (timer == menu_timer)
        refresh_editor();
}

static void CALLBACK changed(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object,
                             LONG child, DWORD thread, DWORD time)
{
    (void)hook;
    (void)thread;
    (void)time;
    switch (event) {
    case EVENT_SYSTEM_MENUSTART:
    case EVENT_SYSTEM_MENUPOPUPSTART:
        menu_open = TRUE;
        publish(NULL);
        break;
    case EVENT_OBJECT_SHOW:
    case EVENT_OBJECT_HIDE: {
        if (object != OBJID_WINDOW || child != CHILDID_SELF)
            break;
        // A dialog or editor can get focus before its parent becomes visible.
        // Wine also shows its menu popup without changing the Win32 focus.
        WCHAR name[32];
        const BOOL popup = event == EVENT_OBJECT_SHOW &&
            GetClassNameW(window, name, sizeof(name) / sizeof(name[0])) &&
            !wcscmp(name, L"#32768");
        if (popup) {
            menu_open = TRUE;
            publish(NULL);
        } else if (event == EVENT_OBJECT_HIDE && menu_open) {
            // Closing a Wine popup can leave the menu bar active. Wine does
            // not always emit a later menu-end event when that capture ends.
            // Check only during the handoff, until the menu releases input.
            if (!menu_timer)
                menu_timer = SetTimer(NULL, 0, 100, menu_check);
            refresh_editor();
        } else if (!menu_open) {
            refresh_editor();
        }
        break;
    }
    case EVENT_SYSTEM_FOREGROUND:
    case EVENT_OBJECT_FOCUS:
    case EVENT_SYSTEM_MENUEND:
    case EVENT_SYSTEM_MENUPOPUPEND:
        refresh_editor();
        break;
    }
}

void wtg_editor_focus_start(void)
{
    WCHAR value[8], *end;
    const DWORD size = GetEnvironmentVariableW(L"UML_XIM_EDITOR_PORT", value, sizeof(value) / sizeof(value[0]));
    if (!size || size >= sizeof(value) / sizeof(value[0]))
        return;
    unsigned long number = wcstoul(value, &end, 10);
    WSADATA winsock;
    if (*end || !number || number > 65535 || WSAStartup(MAKEWORD(2, 2), &winsock))
        return;
    port = (unsigned short)number;
    SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MENUPOPUPEND, NULL, changed, 0, 0,
                    WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_FOCUS, NULL, changed, 0, 0,
                    WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    refresh_editor();
}
