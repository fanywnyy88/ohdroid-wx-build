/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_OHOS_INITRAMFS_SOURCE_HPP
#define UML_OHOS_INITRAMFS_SOURCE_HPP

#include <cerrno>
#include <cstdint>

namespace uml::ohos {

/* Checks the caller's initramfs descriptor without touching the backing file.
 * fd = -1 with a zero offset and length selects a direct root boot; any other
 * negative descriptor or an incomplete sentinel is invalid. */
constexpr int check_initramfs_descriptor(int fd, std::uint64_t offset, std::uint64_t length)
{
    if (fd == -1)
        return offset == 0 && length == 0 ? 0 : EINVAL;
    if (fd < 0 || length == 0)
        return EINVAL;
    return 0;
}

/* Adds the backing-file contract: a provided initramfs is a non-empty regular
 * file that contains the requested byte range. The absent sentinel has no
 * backing file to inspect. */
constexpr int check_initramfs_backing(int fd, std::uint64_t offset, std::uint64_t length,
    bool regular_file, std::uint64_t file_size)
{
    if (const int error = check_initramfs_descriptor(fd, offset, length))
        return error;
    if (fd == -1)
        return 0;
    if (!regular_file || file_size == 0 || offset > file_size || length > file_size - offset)
        return EINVAL;
    return 0;
}

} // namespace uml::ohos
#endif
