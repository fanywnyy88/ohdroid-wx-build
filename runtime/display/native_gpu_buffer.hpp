// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "memory/gpu_buffer_backing.hpp"

#include <native_buffer/native_buffer.h>

namespace uml::ohos {

// A CPU-visible OHOS NativeBuffer. Creation, import and destruction run on
// the renderer thread. Import retains a reference independent of the caller.
class NativeGpuBuffer final {
public:
    static std::unique_ptr<NativeGpuBuffer> allocate(const char *cacheDir,
        const OH_NativeBuffer_Config &config, std::size_t length);
    static std::unique_ptr<NativeGpuBuffer> import(const char *cacheDir,
        OH_NativeBuffer *native, std::size_t length);

    [[nodiscard]] OH_NativeBuffer *native() const noexcept { return native_.get(); }
    [[nodiscard]] const GpuBufferBacking &backing() const noexcept { return *backing_; }

private:
    using NativeReference = std::unique_ptr<OH_NativeBuffer, decltype(&OH_NativeBuffer_Unreference)>;
    NativeGpuBuffer(NativeReference native, std::unique_ptr<GpuBufferBacking> backing) noexcept;
    static std::unique_ptr<NativeGpuBuffer> bind(const char *cacheDir, NativeReference native,
        std::size_t length);

    NativeReference native_;
    std::unique_ptr<GpuBufferBacking> backing_;
};

} // namespace uml::ohos
