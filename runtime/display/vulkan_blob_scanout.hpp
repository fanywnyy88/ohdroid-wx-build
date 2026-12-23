// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "platform/descriptor.hpp"

#include <cstdint>
#include <memory>

struct OH_NativeBuffer;

namespace uml::ohos {

// The GPU worker owns this presenter and all of its Vulkan submissions. The
// producer must complete writes and keep the source immutable while it is
// scanned out. The submission itself retains the imported source allocation.
class VulkanBlobScanout final {
public:
    struct Result {
        int error = 0;
        bool displayed = false;
    };
    struct Extent {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };
    struct LinearBuffer {
        std::uint64_t size = 0;
        std::uint32_t stride = 0;
        std::uint32_t offset = 0;
    };

    class PrimeTexture final {
    public:
        ~PrimeTexture();
        OH_NativeBuffer *image() const noexcept;
        // A missing input fence means the corresponding access already finished.
        // A failed submission invalidates this view.
        bool copy(uml::platform::UniqueDescriptor producer, uml::platform::UniqueDescriptor reader,
            uml::platform::UniqueDescriptor &ready);

    private:
        friend class VulkanBlobScanout;
        class State;
        explicit PrimeTexture(std::unique_ptr<State> state);
        std::unique_ptr<State> state_;
        bool failed_ = false;
    };

    VulkanBlobScanout();
    ~VulkanBlobScanout();

    void reset() noexcept;
    void discard() noexcept;
    Extent replay(std::uint64_t surfaceId);
    Result present(std::uint64_t surfaceId, OH_NativeBuffer *source,
        std::uint32_t width, std::uint32_t height, uml::platform::UniqueDescriptor *completed = nullptr);
    std::unique_ptr<PrimeTexture> createPrimeTexture(OH_NativeBuffer *source, Extent extent,
        LinearBuffer layout, bool bgra);

private:
    class Device;
    int ensureDevice();
    std::shared_ptr<Device> device_;
};

} // namespace uml::ohos
