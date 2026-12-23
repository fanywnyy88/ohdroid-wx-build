// SPDX-License-Identifier: GPL-2.0-or-later
#include "memory/shared_backing.hpp"
#ifdef UML_OHOS_GPU_SHARED_BACKING
#include "gpu_buffer_backing.hpp"
#endif

#include <cerrno>
#include <limits>
#include <sys/mman.h>
#include <sys/stat.h>
#include <utility>

namespace uml::memory {

SharedBackingView::SharedBackingView(void *data, std::size_t size, bool owned) noexcept
    : data_{data}, size_{size}, owns_mapping_{owned}
{
}

SharedBackingView::SharedBackingView(SharedBackingView &&other) noexcept
    : data_{std::exchange(other.data_, nullptr)}, size_{std::exchange(other.size_, 0)},
      owns_mapping_{std::exchange(other.owns_mapping_, false)}
{
}

SharedBackingView &SharedBackingView::operator=(SharedBackingView &&other) noexcept
{
    if (this != &other) {
        reset();
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
        owns_mapping_ = std::exchange(other.owns_mapping_, false);
    }
    return *this;
}

void SharedBackingView::reset() noexcept
{
    if (owns_mapping_) {
        const int saved = errno;
        munmap(data_, size_);
        errno = saved;
    }
    data_ = nullptr;
    size_ = 0;
    owns_mapping_ = false;
}

SharedBackingView::~SharedBackingView()
{
    reset();
}

SharedBackingView acquire_shared_backing_view(int fd, std::uint64_t offset,
    std::size_t length, int protection) noexcept
{
    if (!length || offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) ||
        (protection & ~(PROT_READ | PROT_WRITE))) {
        errno = EINVAL;
        return {};
    }
#ifdef UML_OHOS_GPU_SHARED_BACKING
    void *external = nullptr;
    if (uml::ohos::mapGpuBufferBacking(fd, nullptr, length, protection,
            static_cast<off_t>(offset), &external))
        return external == MAP_FAILED ? SharedBackingView{} : SharedBackingView{external, length, true};
#endif
    struct stat status {};
    if (fstat(fd, &status) < 0)
        return {};
    const auto position = static_cast<off_t>(offset);
    if (!S_ISREG(status.st_mode) || status.st_size < position ||
        length > static_cast<std::uint64_t>(status.st_size - position)) {
        errno = EINVAL;
        return {};
    }
    void *data = mmap(nullptr, length, protection, MAP_SHARED, fd, position);
    if (data == MAP_FAILED)
        return {};
    return SharedBackingView{data, length, true};
}

} // namespace uml::memory
