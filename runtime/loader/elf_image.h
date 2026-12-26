/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_OHOS_ELF_IMAGE_H
#define UML_OHOS_ELF_IMAGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct uml_ohos_elf_image {
    uintptr_t load_bias;
    uintptr_t entry;
    size_t length;
};

/* Return zero with the import address, or ENOENT if it is unavailable. */
typedef int (*uml_ohos_elf_resolve)(void *context, const char *name, uintptr_t *address);

/*
 * fd refers to an immutable AArch64 ET_DYN file. window is an exclusively
 * owned, page-aligned, anonymous PROT_NONE reservation. On failure the caller
 * must release the reservation, which can contain partially installed pages.
 * A successful load with no ELF entry returns entry == 0. The caller owns the
 * reservation and fd throughout. Returns zero or a positive errno.
 */
int uml_ohos_elf_load(int fd, void *window, size_t length, uintptr_t bias,
    uml_ohos_elf_resolve resolve, void *context, struct uml_ohos_elf_image *image);

/*
 * Return the page-aligned address of the first PT_LOAD segment of an
 * immutable AArch64 ET_DYN file. Returns zero or a positive errno.
 */
int uml_ohos_elf_first_load(int fd, uintptr_t *first);

#ifdef __cplusplus
}
#endif
#endif
