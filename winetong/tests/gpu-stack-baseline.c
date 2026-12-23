// SPDX-License-Identifier: GPL-2.0-or-later
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

#ifndef M5_COMPILE_SEED
#define M5_COMPILE_SEED 32000
#endif

int main(void)
{
    for (unsigned run = 1; run <= 3; ++run) {
        char command[512];
        const unsigned seed = M5_COMPILE_SEED + run * 64;
        const int length = snprintf(command, sizeof(command),
            "Z:\\WT-M5-probe.exe --baseline %u --only clear,upload,compile "
            "--seconds 5 --tag m5-%u --out Z:\\m5-winetong-%u.jsonl", seed, run, run);
        if (length < 0 || (size_t)length >= sizeof(command))
            return 1;
        STARTUPINFOA startup = {.cb = sizeof(startup)};
        PROCESS_INFORMATION child;
        if (!CreateProcessA("Z:\\WT-M5-probe.exe", command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &child))
            return 1;
        const DWORD waited = WaitForSingleObject(child.hProcess, 120000);
        DWORD code = 1;
        if (waited == WAIT_OBJECT_0)
            GetExitCodeProcess(child.hProcess, &code);
        else
            TerminateProcess(child.hProcess, 1);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        if (code != 0)
            return 1;
        Sleep(1500);
    }
    return 0;
}
