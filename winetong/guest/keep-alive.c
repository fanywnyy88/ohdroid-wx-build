// SPDX-License-Identifier: GPL-2.0-or-later
#include <windows.h>

/* Explorer keeps the virtual desktop alive only while its command-line target
 * runs. This program carries that role. It also restores Wine's taskbar after
 * a game returns the desktop to the full screen size: explorer hides the
 * taskbar on the display change that ends a game mode and nothing maps it back,
 * so the desktop would stay without a Start bar until the session restarts.
 * The window is a hidden tool window. Wine can restore the desktop seconds
 * after the game exits, so the check keeps running until the desktop is back
 * at the session size instead of assuming a fixed delay. */

#define RESTORE_TIMER 1
#define RESTORE_DELAY_MS 1000
#define SETTLE_TICKS 10
#define FOREGROUND_HANDOFF_MS 2000

void wtg_editor_focus_start(void);

static int start_cx;
static int start_cy;
static UINT settle_ticks;
static HWND fullscreen_window;
static HWND minimized_fullscreen;
static RECT minimized_icon;
static DWORD foreground_process;
static DWORD previous_foreground_process;
static DWORD foreground_changed_at;

static BOOL covers_mode(const RECT *rect, const DEVMODEW *mode)
{
    return rect->left <= 0 && rect->top <= 0 &&
        rect->right >= (LONG)mode->dmPelsWidth && rect->bottom >= (LONG)mode->dmPelsHeight;
}

static void remember_fullscreen(void)
{
    HWND window = GetForegroundWindow();
    DEVMODEW mode = { .dmSize = sizeof(mode) };
    RECT rect;

    if (window && !IsIconic(window) && GetWindowRect(window, &rect) &&
        EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &mode) &&
        ((LONG)mode.dmPelsWidth != start_cx || (LONG)mode.dmPelsHeight != start_cy) &&
        covers_mode(&rect, &mode))
        fullscreen_window = window;
}

static void CALLBACK foreground_changed(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object,
                                       LONG child, DWORD thread, DWORD time)
{
    DWORD process = 0;

    (void)hook;
    (void)event;
    (void)thread;
    if (object != OBJID_WINDOW || child != CHILDID_SELF)
        return;
    GetWindowThreadProcessId(window, &process);
    if (process && process != foreground_process) {
        previous_foreground_process = foreground_process;
        foreground_process = process;
        foreground_changed_at = time;
    }
}

/* An exclusive-mode application can minimize without releasing the display
 * mode. Explorer's task buttons then remain outside the virtual desktop. */
static void CALLBACK minimized(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object,
                               LONG child, DWORD thread, DWORD time)
{
    DEVMODEW current = { .dmSize = sizeof(current) };
    DEVMODEW desktop = { .dmSize = sizeof(desktop) };
    WINDOWPLACEMENT placement = { .length = sizeof(placement) };
    HWND foreground;
    RECT rect;
    DWORD process = 0;
    BOOL held_foreground;

    (void)hook;
    (void)event;
    (void)thread;
    if (object != OBJID_WINDOW || child != CHILDID_SELF || !IsIconic(window) ||
        GetAncestor(window, GA_ROOT) != window || GetWindow(window, GW_OWNER) ||
        !GetWindowPlacement(window, &placement))
        return;
    GetWindowThreadProcessId(window, &process);
    /* A game can lose activation and minimize before the timer sees it at
     * fullscreen size. The closing splash window can be in the same process. */
    held_foreground = process && (process == foreground_process ||
        (process == previous_foreground_process && time - foreground_changed_at <= FOREGROUND_HANDOFF_MS));
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &current) ||
        !EnumDisplaySettingsW(NULL, ENUM_REGISTRY_SETTINGS, &desktop) ||
        (current.dmPelsWidth == desktop.dmPelsWidth && current.dmPelsHeight == desktop.dmPelsHeight) ||
        (!held_foreground && window != fullscreen_window && !covers_mode(&placement.rcNormalPosition, &current)))
        return;
    foreground = GetForegroundWindow();
    if (foreground && foreground != window && !IsIconic(foreground) &&
        GetWindowRect(foreground, &rect) && covers_mode(&rect, &current))
        return;
    if (ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL) == DISP_CHANGE_SUCCESSFUL) {
        minimized_fullscreen = window;
        SetRectEmpty(&minimized_icon);
        fullscreen_window = NULL;
    }
}

static void restore_taskbar(void)
{
    HWND taskbar = FindWindowA("Shell_TrayWnd", NULL);
    RECT rect;
    int height = 20;

    if (taskbar == NULL)
        return;
    if (GetWindowRect(taskbar, &rect) && rect.bottom > rect.top)
        height = rect.bottom - rect.top;
    SetWindowPos(taskbar, HWND_TOP, 0, start_cy - height, start_cx, height,
        SWP_SHOWWINDOW | SWP_NOACTIVATE);
}

static LRESULT CALLBACK keep_alive_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    (void)lparam;

    switch (message) {
    case WM_DISPLAYCHANGE:
        remember_fullscreen();
        settle_ticks = SETTLE_TICKS;
        SetTimer(hwnd, RESTORE_TIMER, RESTORE_DELAY_MS, NULL);
        return 0;
    case WM_TIMER: {
        HWND taskbar;

        if (wparam != RESTORE_TIMER)
            break;
        if (GetSystemMetrics(SM_CXSCREEN) != start_cx ||
            GetSystemMetrics(SM_CYSCREEN) != start_cy) {
            /* A game is still using its own mode; wait for the restore. */
            remember_fullscreen();
            settle_ticks = SETTLE_TICKS;
            return 0;
        }
        taskbar = FindWindowA("Shell_TrayWnd", NULL);
        if (taskbar != NULL && !IsWindowVisible(taskbar))
            restore_taskbar();
        if (taskbar != NULL && minimized_fullscreen != NULL) {
            HWND foreground = GetForegroundWindow();

            if (!IsIconic(minimized_fullscreen))
                minimized_fullscreen = NULL;
            else {
                RECT icon;

                /* X11 hides minimized window icons off screen when the
                 * taskbar is visible. This window minimized while it was
                 * hidden. Finish that transition now so the icon cannot
                 * grab the pointer again. */
                if (GetWindowRect(minimized_fullscreen, &icon) &&
                    icon.right > 0 && icon.bottom > 0) {
                    minimized_icon = icon;
                    SetWindowPos(minimized_fullscreen, NULL, -32000, -32000, 0, 0,
                        SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE |
                        SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS);
                } else {
                    RECT clip, intersection;
                    BOOL clip_on_icon = GetClipCursor(&clip) &&
                        IntersectRect(&intersection, &clip, &minimized_icon) &&
                        EqualRect(&clip, &intersection);

                    /* A minimized foreground window can still own the clip.
                     * Free it without transferring focus to the taskbar. */
                    if (foreground == minimized_fullscreen || foreground == taskbar ||
                        foreground == NULL || clip_on_icon)
                        ClipCursor(NULL);
                    minimized_fullscreen = NULL;
                }
            }
        }
        /* Wine can hide the bar again shortly after the restore. */
        if (settle_ticks > 0 && --settle_ticks == 0) {
            minimized_fullscreen = NULL;
            KillTimer(hwnd, RESTORE_TIMER);
        }
        return 0;
    }
    }
    return DefWindowProcA(hwnd, message, wparam, lparam);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command, int show)
{
    static const char class_name[] = "WineTongKeepAlive";
    WNDCLASSA window_class = {0};
    HWND window;
    MSG message;
    HWINEVENTHOOK foreground_hook;
    HWINEVENTHOOK minimize_hook;

    (void)previous;
    (void)command;
    (void)show;
    start_cx = GetSystemMetrics(SM_CXSCREEN);
    start_cy = GetSystemMetrics(SM_CYSCREEN);
    window_class.lpfnWndProc = keep_alive_proc;
    window_class.hInstance = instance;
    window_class.lpszClassName = class_name;
    if (!RegisterClassA(&window_class))
        return 1;
    window = CreateWindowExA(WS_EX_TOOLWINDOW, class_name, class_name, 0,
        0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (window == NULL)
        return 1;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground_process);
    foreground_hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
        NULL, foreground_changed, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    minimize_hook = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZESTART,
        NULL, minimized, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    wtg_editor_focus_start();
    while (GetMessageA(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageA(&message);
    }
    if (minimize_hook)
        UnhookWinEvent(minimize_hook);
    if (foreground_hook)
        UnhookWinEvent(foreground_hook);
    return 0;
}
