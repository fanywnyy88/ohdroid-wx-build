// SPDX-License-Identifier: GPL-2.0-or-later
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint64_t filetime_ticks(FILETIME value)
{
    return ((uint64_t)value.dwHighDateTime << 32) | value.dwLowDateTime;
}

static int win_clock(int clock, struct timespec *out)
{
    if (clock == CLOCK_THREAD_CPUTIME_ID) {
        FILETIME create, exit, kernel, user;
        if (!GetThreadTimes(GetCurrentThread(), &create, &exit, &kernel, &user))
            return -1;
        uint64_t ticks = filetime_ticks(kernel) + filetime_ticks(user);
        out->tv_sec = ticks / 10000000;
        out->tv_nsec = (ticks % 10000000) * 100;
    } else {
        static LARGE_INTEGER frequency;
        LARGE_INTEGER ticks;
        if ((!frequency.QuadPart && !QueryPerformanceFrequency(&frequency)) ||
            !QueryPerformanceCounter(&ticks))
            return -1;
        out->tv_sec = ticks.QuadPart / frequency.QuadPart;
        out->tv_nsec = (ticks.QuadPart % frequency.QuadPart) * 1000000000 / frequency.QuadPart;
    }
    return 0;
}

// Share the Vulkan commands, copy workload and result format with Linux.
#define clock_gettime win_clock
#define aligned_alloc(alignment, bytes) _aligned_malloc(bytes, alignment)
#define free _aligned_free
#define VULKAN_UPLOAD_EMBEDDED
#include "vulkan-upload.c"
#undef free
#undef aligned_alloc
#undef clock_gettime

#if defined(REP_COPY) || defined(PAIRED_COPY)
static void *rep_copy(void *dst, const void *src, size_t length)
{
    void *start = dst;
    __asm__ volatile ("rep movsb" : "+D"(dst), "+S"(src), "+c"(length) : : "memory");
    return start;
}
#endif

#ifdef PAIRED_COPY
static void *sse2_copy(void *dst, const void *src, size_t length)
{
    void *out = dst;
    const unsigned char *end = (const unsigned char *)src + length;
    // The forward, aligned 64-byte body used by the stock UCRT copy.
    __asm__ volatile (
        "1:\n\t"
        "movdqu 0(%[src]), %%xmm0\n\t"
        "movdqu 16(%[src]), %%xmm1\n\t"
        "movdqu 32(%[src]), %%xmm2\n\t"
        "movdqu 48(%[src]), %%xmm3\n\t"
        "movdqa %%xmm0, 0(%[dst])\n\t"
        "movdqa %%xmm1, 16(%[dst])\n\t"
        "movdqa %%xmm2, 32(%[dst])\n\t"
        "movdqa %%xmm3, 48(%[dst])\n\t"
        "add $64, %[src]\n\t"
        "add $64, %[dst]\n\t"
        "cmp %[end], %[src]\n\t"
        "jne 1b"
        : [src] "+&r"(src), [dst] "+&r"(dst) : [end] "r"(end)
        : "cc", "memory", "xmm0", "xmm1", "xmm2", "xmm3");
    return out;
}

static void *sse2_hot(void *dst, const void *src, size_t length)
{
    for (size_t done = 0; done < length; done += Page)
        sse2_copy(dst, src, Page);
    return dst;
}

static void *rep_hot(void *dst, const void *src, size_t length)
{
    for (size_t done = 0; done < length; done += Page)
        rep_copy(dst, src, Page);
    return dst;
}

#define OUTPUT_STEM "vulkan-upload-paired"
static const struct copy_case cases[] = {
    {"ucrt", memcpy, 0}, {"sse2", sse2_copy, 0}, {"rep", rep_copy, 0},
    {"sse2-hot", sse2_hot, 1}, {"rep-hot", rep_hot, 1},
};
#elif defined(REP_COPY)
#define OUTPUT_STEM "vulkan-upload-rep"
static const struct copy_case cases[] = {{"rep", rep_copy, 0}};
#else
#if defined(CACHED_STAGING_PROBE) && CACHED_STAGING_PROBE == 2
#define OUTPUT_STEM "vulkan-upload-vector"
#elif defined(CACHED_STAGING_PROBE)
#define OUTPUT_STEM "vulkan-upload-cached"
#elif defined(CACHED_STAGING_COMPARISON)
#define OUTPUT_STEM "vulkan-upload-direct"
#else
#define OUTPUT_STEM "vulkan-upload-ucrt"
#endif
static const struct copy_case cases[] = {{"ucrt", memcpy, 0}};
#endif

int main(void)
{
    if (!freopen("Z:\\" OUTPUT_STEM ".tsv", "w", stdout) ||
        !freopen("Z:\\" OUTPUT_STEM ".err", "w", stderr))
        return EXIT_FAILURE;
    return run_upload("Venus", cases, sizeof(cases) / sizeof(cases[0]));
}
