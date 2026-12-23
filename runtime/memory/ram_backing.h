#ifndef UML_OHOS_RAM_BACKING_H
#define UML_OHOS_RAM_BACKING_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns an unlinked file descriptor owned by the caller. */
int uml_ohos_ram_open(const char *sandbox_directory);

/* The caller owns a page-aligned reservation dedicated to RAM and serializes
 * replacements within it. The backing must stay at least as large as the
 * mapped file ranges for the lifetime of the mappings.
 */
void *uml_ohos_ram_map(void *window, size_t window_size, size_t slot_offset,
                      size_t length, int fd, off_t file_offset, int protection);
int uml_ohos_ram_reset(void *window, size_t window_size, size_t slot_offset,
                       size_t length);

#ifdef __cplusplus
}
#endif

#endif
