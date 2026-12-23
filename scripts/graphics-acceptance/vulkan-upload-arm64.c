// SPDX-License-Identifier: GPL-2.0-or-later
#define VULKAN_UPLOAD_EMBEDDED
#include "vulkan-upload.c"

// Compare the same four 16-byte loads and stores with different barriers.
#define ARM_COPY(name, after_load, after_store, after_block) \
static void *name(void *dst, const void *src, size_t length) \
{ \
    void *start = dst; \
    const unsigned char *end = (const unsigned char *)src + length; \
    __asm__ volatile ( \
        "1:\n\t" \
        "ldr q0, [%[src]]\n\t" after_load \
        "ldr q1, [%[src], #16]\n\t" after_load \
        "ldr q2, [%[src], #32]\n\t" after_load \
        "ldr q3, [%[src], #48]\n\t" after_load \
        "str q0, [%[dst]]\n\t" after_store \
        "str q1, [%[dst], #16]\n\t" after_store \
        "str q2, [%[dst], #32]\n\t" after_store \
        "str q3, [%[dst], #48]\n\t" after_store after_block \
        "add %[src], %[src], #64\n\t" \
        "add %[dst], %[dst], #64\n\t" \
        "cmp %[src], %[end]\n\t" \
        "b.ne 1b" \
        : [src] "+&r"(src), [dst] "+&r"(dst) : [end] "r"(end) \
        : "cc", "memory", "v0", "v1", "v2", "v3"); \
    return start; \
}

#define DMB "dmb ish\n\t"
ARM_COPY(arm_plain, "", "", "")
ARM_COPY(arm_load_dmb, DMB, "", "")
ARM_COPY(arm_store_dmb, "", DMB, "")
ARM_COPY(arm_all_dmb, DMB, DMB, "")
ARM_COPY(arm_block_dmb, "", "", DMB)
#undef DMB
#undef ARM_COPY

int main(void)
{
    const struct copy_case cases[] = {
        {"native-plain", arm_plain, 0}, {"native-load-dmb", arm_load_dmb, 0},
        {"native-store-dmb", arm_store_dmb, 0}, {"native-all-dmb", arm_all_dmb, 0},
        {"native-block-dmb", arm_block_dmb, 0},
    };
    return run_upload("Venus", cases, sizeof(cases) / sizeof(cases[0]));
}
