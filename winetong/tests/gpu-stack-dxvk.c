/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Install or restore the DXVK 2.6.2 DLL pair in the running Wine prefix.
 *
 * The product media used for the graphics-stack probe may ship without
 * DXVK. This helper copies the verified release DLLs from the Z: share into
 * system32/syswow64, backs up the Wine builtins on first install, and sets
 * the per-user d3d11/dxgi native overrides. restore puts the backups back
 * and removes the overrides.
 *
 * Usage (Wine command line or the launcher's play button):
 *   gpu-stack-dxvk.exe install
 *   gpu-stack-dxvk.exe restore
 *
 * Expects Z:\dxvk-<arch>-<name>.dll next to the executable (the Z: root is
 * writable as individual files but not as new directories).
 * Writes Z:\dxvk-setup.log and prints WINETONG_DXVK_SETUP=<action>.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static FILE *g_log;

static void log_line(const char *format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    printf("%s\n", message);
    fflush(stdout);
    if (g_log) {
        fprintf(g_log, "%s\n", message);
        fflush(g_log);
    }
}

static bool copy_file(const wchar_t *source, const wchar_t *destination)
{
    if (!CopyFileW(source, destination, FALSE)) {
        log_line("copy failed error=%lu source=%ls destination=%ls", GetLastError(),
            source, destination);
        return false;
    }
    return true;
}

static bool file_exists(const wchar_t *path)
{
    const DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static bool set_override(const wchar_t *name, const wchar_t *value)
{
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Wine\\DllOverrides", 0, NULL, 0,
        KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) {
        log_line("registry open failed");
        return false;
    }
    const DWORD bytes = (DWORD)((wcslen(value) + 1) * sizeof(wchar_t));
    const LONG status = RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value, bytes);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) {
        log_line("registry set failed for %ls status=%ld", name, status);
        return false;
    }
    return true;
}

static bool delete_override(const wchar_t *name)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Wine\\DllOverrides", 0, KEY_SET_VALUE,
        &key) != ERROR_SUCCESS)
        return true;
    RegDeleteValueW(key, name);
    RegCloseKey(key);
    return true;
}

int main(int argc, char **argv)
{
    const bool marker = file_exists(L"Z:\\dxvk-restore.txt");
    const bool restore = marker || (argc > 1 && !strcmp(argv[1], "restore"));
    const bool install = !marker && (argc <= 1 || !strcmp(argv[1], "install"));
    if (!install && !restore) {
        fprintf(stderr, "usage: %s [install|restore]\n", argv[0]);
        return 2;
    }
    g_log = fopen("Z:\\dxvk-setup.log", "wb");
    const wchar_t *archives[] = {L"x64", L"x32"};
    const wchar_t *directories[] = {L"system32", L"syswow64"};
    const wchar_t *names[] = {L"d3d11.dll", L"dxgi.dll"};
    wchar_t windows[MAX_PATH];
    if (!GetWindowsDirectoryW(windows, MAX_PATH)) {
        log_line("GetWindowsDirectory failed error=%lu", GetLastError());
        if (g_log) fclose(g_log);
        return 1;
    }
    bool success = true;
    for (unsigned archive = 0; archive < 2; ++archive) {
        for (unsigned index = 0; index < 2; ++index) {
            wchar_t target[MAX_PATH], backup[MAX_PATH], source[MAX_PATH];
            swprintf(target, MAX_PATH, L"%ls\\%ls\\%ls", windows, directories[archive], names[index]);
            swprintf(backup, MAX_PATH, L"%ls.winetong-backup", target);
            swprintf(source, MAX_PATH, L"Z:\\dxvk-%ls-%ls", archives[archive], names[index]);
            if (install) {
                if (!file_exists(backup) && file_exists(target) && !copy_file(target, backup))
                    success = false;
                if (!copy_file(source, target))
                    success = false;
            } else if (file_exists(backup)) {
                if (!copy_file(backup, target))
                    success = false;
                else
                    DeleteFileW(backup);
            }
        }
    }
    if (install) {
        success = set_override(L"d3d11", L"native") && success;
        success = set_override(L"dxgi", L"native") && success;
    } else {
        success = delete_override(L"d3d11") && success;
        success = delete_override(L"dxgi") && success;
        DeleteFileW(L"Z:\\dxvk-restore.txt");
    }
    log_line("WINETONG_DXVK_SETUP=%s status=%d", install ? "install" : "restore",
        success ? 0 : 1);
    if (g_log) fclose(g_log);
    return success ? 0 : 1;
}
