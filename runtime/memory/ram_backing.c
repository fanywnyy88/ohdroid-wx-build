#include "ram_backing.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

int uml_ohos_ram_open(const char *sandbox_directory)
{
    char path[PATH_MAX];

    if (sandbox_directory == NULL || sandbox_directory[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    const int length = snprintf(path, sizeof(path), "%s/uml-ram.XXXXXX", sandbox_directory);
    if (length < 0 || (size_t)length >= sizeof(path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    const int fd = mkostemp(path, O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (unlink(path) == 0)
        return fd;

    const int error = errno;
    close(fd);
    errno = error;
    return -1;
}

static int validate_slot(void *window, size_t window_size, size_t slot_offset,
                         size_t length, size_t page)
{
    const uintptr_t base = (uintptr_t)window;
    if (window == NULL || window == MAP_FAILED || length == 0 ||
        window_size > UINTPTR_MAX - base || slot_offset > window_size ||
        length > window_size - slot_offset ||
        base % page || slot_offset % page || length % page) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

void *uml_ohos_ram_map(void *window, size_t window_size, size_t slot_offset,
                      size_t length, int fd, off_t file_offset, int protection)
{
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || file_offset < 0 || file_offset % page ||
        (protection & ~(PROT_READ | PROT_WRITE))) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (validate_slot(window, window_size, slot_offset, length, (size_t)page) < 0)
        return MAP_FAILED;

    struct stat status;
    if (fstat(fd, &status) < 0)
        return MAP_FAILED;
    if (!S_ISREG(status.st_mode) || status.st_size < file_offset ||
        (uintmax_t)length > (uintmax_t)(status.st_size - file_offset)) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    return mmap((char *)window + slot_offset, length, protection,
                MAP_SHARED | MAP_FIXED, fd, file_offset);
}

int uml_ohos_ram_reset(void *window, size_t window_size, size_t slot_offset,
                       size_t length)
{
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) {
        errno = EINVAL;
        return -1;
    }
    if (validate_slot(window, window_size, slot_offset, length, (size_t)page) < 0)
        return -1;
    void *result = mmap((char *)window + slot_offset, length, PROT_NONE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    return result == MAP_FAILED ? -1 : 0;
}
