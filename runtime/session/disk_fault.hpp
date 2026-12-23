// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>

namespace uml::ohos {

inline constexpr off_t DiskFaultOffset = 512 * 1024;

class DiskWriteFault {
public:
    int Arm(const char *path)
    {
        if (stat(path, &target_) < 0)
            return errno;
        if (!S_ISREG(target_.st_mode) || target_.st_size <= DiskFaultOffset)
            return EINVAL;
        armed_.store(true, std::memory_order_release);
        return 0;
    }

    ssize_t Write(int fd, const void *data, std::size_t length, off_t offset)
    {
        if (offset >= 0 && offset <= DiskFaultOffset &&
            length > static_cast<std::size_t>(DiskFaultOffset - offset) &&
            armed_.load(std::memory_order_acquire)) {
            struct stat status{};
            if (fstat(fd, &status) == 0 && status.st_dev == target_.st_dev && status.st_ino == target_.st_ino &&
                armed_.exchange(false, std::memory_order_acq_rel)) {
                errno = EIO;
                return -1;
            }
        }
        return pwrite(fd, data, length, offset);
    }

private:
    struct stat target_{};
    std::atomic_bool armed_{};
};

} // namespace uml::ohos
