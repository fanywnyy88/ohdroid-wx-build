/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_OHOS_MEMORY_BRIDGE_H
#define UML_OHOS_MEMORY_BRIDGE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Admit one UML instance into a caller-owned reservation which already
 * contains its ELF at the beginning. The bridge will never replace those
 * image pages with RAM. Return -1 with errno on failure.
 *
 * Begin and end run on the launcher, outside kernel execution. End requires
 * every carrier to be joined and all executor contexts to be released. It
 * retires the software mappings and closes its backing descriptors. The
 * launcher releases the entire native reservation afterwards.
 */
int uml_ohos_memory_begin(void *window, size_t length, size_t image_length,
                          const char *sandbox_directory);
void uml_ohos_memory_end(void);

#ifdef __cplusplus
}
#endif
#endif
