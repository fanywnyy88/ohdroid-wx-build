// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "platform/descriptor.hpp"

#include <cstddef>
#include <memory>
#include <sys/types.h>
#include <utility>

namespace uml::ohos {

// Owns a bounded, CPU-mappable graphics allocation descriptor and its vhost
// handle. Keep the allocation owner alive until all views and guest mappings
// have been revoked. The backing descriptor may refer to a device.
class GpuBufferBacking final {
public:
    static std::unique_ptr<GpuBufferBacking> import(const char *cacheDir, int backingFd,
        std::size_t length);
    ~GpuBufferBacking();

    [[nodiscard]] std::size_t size() const noexcept { return length_; }
    [[nodiscard]] uml::platform::UniqueDescriptor exportHandle() const noexcept;

private:
    using Identity = std::pair<dev_t, ino_t>;

    GpuBufferBacking(uml::platform::UniqueDescriptor token, uml::platform::UniqueDescriptor backing,
        Identity identity, std::size_t length) noexcept;

    uml::platform::UniqueDescriptor token_;
    uml::platform::UniqueDescriptor backing_;
    Identity identity_;
    std::size_t length_;
};

// A true result means the handle was recognized, including a rejected or
// failed mapping. The caller owns a successful mapping.
bool mapGpuBufferBacking(int fd, void *address, std::size_t length, int protection,
    off_t offset, void **result) noexcept;

} // namespace uml::ohos
