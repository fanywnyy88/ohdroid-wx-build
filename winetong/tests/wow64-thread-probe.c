/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

static DWORD WINAPI thread_entry(void *argument)
{
    FILETIME creation, exit_time, kernel, user;

    if (!GetThreadTimes(GetCurrentThread(), &creation, &exit_time, &kernel, &user))
        return 1;
    return *(DWORD *)argument;
}

int main(void)
{
    DWORD expected = 37;
    DWORD code = 0;
    HANDLE thread;
    BOOL wow64 = FALSE;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!IsWow64Process(GetCurrentProcess(), &wow64) || !wow64) {
        printf("WINETONG_WOW64_THREAD_REQUIRES_WOW64\n");
        return 2;
    }
    printf("WINETONG_WOW64_THREAD_CREATE\n");
    thread = CreateThread(NULL, 0, thread_entry, &expected, 0, NULL);
    if (!thread) return 1;
    if (WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0 || !GetExitCodeThread(thread, &code)) {
        CloseHandle(thread);
        return 1;
    }
    CloseHandle(thread);
    printf("WINETONG_WOW64_THREAD_RESULT code=%lu\n", (unsigned long)code);
    return code == expected ? 0 : 1;
}
