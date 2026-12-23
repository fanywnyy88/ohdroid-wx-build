// SPDX-License-Identifier: GPL-2.0-or-later
/* Locked read-modify-write instructions on operands that are not naturally
 * aligned, run from four threads. x86 accepts a locked operand at any
 * address. The x86 engine takes an exclusive access at that address when the
 * host completes a misaligned atomic (FEAT_LSE2) and the process-wide split
 * lock otherwise, so this program checks both modes on a device: every
 * operand ends at its expected value and every read-modify-write returned a
 * distinct old value. A result file goes beside the executable, or at the
 * path given as the first argument; the message box repeats it. */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

#define THREADS 4
#define ITERATIONS 200000

/* Sixteen-byte aligned, so the offsets below name their granules exactly. */
static unsigned char buffer[64] __attribute__((aligned(16)));
/* 32-bit and 64-bit read-modify-writes inside one granule. */
static int32_t *const xadd32 = (int32_t *)(buffer + 3);
static int64_t *const xadd64 = (int64_t *)(buffer + 7);
static int64_t *const cas64 = (int64_t *)(buffer + 19);
static uint32_t *const or32 = (uint32_t *)(buffer + 27);
/* A 64-bit operand across a granule: the split lock takes it in both modes. */
static int64_t *const cross64 = (int64_t *)(buffer + 45);
static uint32_t *const xchg32 = (uint32_t *)(buffer + 59);

static int64_t returned32[THREADS];
static int64_t returned64[THREADS];
static int64_t returned_cross[THREADS];
static uint32_t exchanges[THREADS];

static DWORD WINAPI worker(LPVOID parameter)
{
    const uintptr_t thread = (uintptr_t)parameter;
    int64_t sum32 = 0, sum64 = 0, sum_cross = 0;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < ITERATIONS; ++i) {
        sum32 += __atomic_fetch_add(xadd32, 1, __ATOMIC_SEQ_CST);
        sum64 += __atomic_fetch_add(xadd64, 1, __ATOMIC_SEQ_CST);
        int64_t expected = __atomic_load_n(cas64, __ATOMIC_SEQ_CST);
        while (!__atomic_compare_exchange_n(cas64, &expected, expected + 1, 0,
               __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        }
        (void)__atomic_fetch_or(or32, 1u << (i & 31), __ATOMIC_SEQ_CST);
        sum_cross += __atomic_fetch_add(cross64, 1, __ATOMIC_SEQ_CST);
        const uint32_t old = __atomic_exchange_n(xchg32, (uint32_t)thread + 1, __ATOMIC_SEQ_CST);
        seen |= old;
    }
    returned32[thread] = sum32;
    returned64[thread] = sum64;
    returned_cross[thread] = sum_cross;
    exchanges[thread] = seen;
    return 0;
}

static void write_report(const wchar_t *path, const char *text)
{
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    (void)WriteFile(file, text, (DWORD)lstrlenA(text), &written, NULL);
    (void)CloseHandle(file);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command, int show)
{
    (void)instance;
    (void)previous;
    (void)command;
    (void)show;

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t path[MAX_PATH];
    if (argc > 1) {
        lstrcpynW(path, argv[1], MAX_PATH);
    } else {
        const DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
        path[length > 0 ? length : 0] = L'\0';
        wchar_t *slash = wcsrchr(path, L'\\');
        lstrcpynW(slash ? slash + 1 : path, L"atomic-probe-result.txt",
            (int)(MAX_PATH - (slash ? slash + 1 - path : 0)));
    }

    HANDLE threads[THREADS];
    const ULONGLONG start = GetTickCount64();
    for (uintptr_t t = 0; t < THREADS; ++t)
        threads[t] = CreateThread(NULL, 1 << 20, worker, (LPVOID)t, 0, NULL);
    for (int t = 0; t < THREADS; ++t)
        (void)WaitForSingleObject(threads[t], INFINITE);
    const ULONGLONG elapsed = GetTickCount64() - start;

    const int64_t total = (int64_t)THREADS * ITERATIONS;
    /* The n-th increment of a zero-based counter returns n - 1. */
    const int64_t triangle = total * (total - 1) / 2;
    int64_t sum32 = 0, sum64 = 0, sum_cross = 0;
    uint32_t seen = 0;
    for (int t = 0; t < THREADS; ++t) {
        sum32 += returned32[t];
        sum64 += returned64[t];
        sum_cross += returned_cross[t];
        seen |= exchanges[t];
    }
    const int32_t final32 = __atomic_load_n(xadd32, __ATOMIC_SEQ_CST);
    const int64_t final64 = __atomic_load_n(xadd64, __ATOMIC_SEQ_CST);
    const int64_t final_cas = __atomic_load_n(cas64, __ATOMIC_SEQ_CST);
    const uint32_t final_or = __atomic_load_n(or32, __ATOMIC_SEQ_CST);
    const int64_t final_cross = __atomic_load_n(cross64, __ATOMIC_SEQ_CST);
    const uint32_t final_xchg = __atomic_load_n(xchg32, __ATOMIC_SEQ_CST);

    int failed = 0;
    char text[2048];
    int length = 0;
#define CHECK(condition, label, actual, expected) \
    do { \
        const int ok = (condition); \
        failed += !ok; \
        length += _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE, \
            "%s %s actual=%lld expected=%lld\n", ok ? "PASS" : "FAIL", label, \
            (long long)(actual), (long long)(expected)); \
    } while (0)
    CHECK(final32 == total, "lock xadd 32-bit at offset 3", final32, total);
    CHECK(sum32 == triangle, "lock xadd 32-bit returned values", sum32, triangle);
    CHECK(final64 == total, "lock xadd 64-bit at offset 7", final64, total);
    CHECK(sum64 == triangle, "lock xadd 64-bit returned values", sum64, triangle);
    CHECK(final_cas == total, "lock cmpxchg 64-bit at offset 19", final_cas, total);
    CHECK(final_or == 0xffffffffu, "lock or 32-bit at offset 27", final_or, 0xffffffffu);
    CHECK(final_xchg >= 1 && final_xchg <= THREADS && seen <= THREADS,
        "lock xchg 32-bit at offset 59", final_xchg, THREADS);
    CHECK(final_cross == total, "lock xadd 64-bit across a granule", final_cross, total);
    CHECK(sum_cross == triangle, "lock xadd 64-bit across a granule returned values",
        sum_cross, triangle);
    length += _snprintf_s(text + length, sizeof(text) - length, _TRUNCATE,
        "threads=%d iterations=%d elapsed_ms=%llu\nRESULT: %s\n", THREADS, ITERATIONS,
        (unsigned long long)elapsed, failed ? "FAIL" : "PASS");
    (void)LocalFree(argv);
    write_report(path, text);

    wchar_t message[2048];
    MultiByteToWideChar(CP_UTF8, 0, text, -1, message, 2048);
    MessageBoxW(NULL, message, L"WineTong atomic probe", failed ? MB_OK | MB_ICONERROR : MB_OK);
    return failed;
}
