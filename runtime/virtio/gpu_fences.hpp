// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "deferred_fences.hpp"
#include "platform/descriptor.hpp"
#include "protocol.hpp"
#include "vhost_user_device.hpp"

#include <chrono>
#include <vector>

namespace uml::ohos {

// A single vhost worker owns submissions and polls the renderer. Fence cookies
// are host-generated; the guest's fence ID and ring travel in its response.
class GpuFences final {
public:
    using Clock = std::chrono::steady_clock;

    explicit GpuFences(int scanoutFd);

    [[nodiscard]] int descriptor() const noexcept { return events_.get(); }
    [[nodiscard]] bool full() const noexcept { return entries_.size() == capacity_; }
    std::uint32_t add(std::uint64_t requestId, uml::gpu::protocol::GpuControlHeader response,
        std::uint32_t context, std::uint32_t ring, Clock::time_point now);
    bool watchSyncFile(std::uint64_t requestId, uml::gpu::protocol::GpuControlHeader response,
        uml::platform::UniqueDescriptor &syncFile);
    void retire(std::uint32_t context, std::uint32_t ring, std::uint64_t cookie) noexcept;
    void fail(std::uint32_t cookie) noexcept;
    void forgetContext(std::uint32_t context) noexcept;
    std::size_t expire(Clock::time_point now) noexcept;
    void trackRendererWork(Clock::time_point now);
    [[nodiscard]] bool rendererPollDue(Clock::time_point now) const noexcept;
    [[nodiscard]] std::size_t pendingRenderer() const noexcept { return pendingRenderer_; }
    [[nodiscard]] bool hasCompletion() const noexcept;
    void finishPoll(Clock::time_point now, bool timerTick, bool progressed, bool rendererHasWork);
    void reset() noexcept;

    struct Events {
        bool scanout = false;
        bool timer = false;
    };

    [[nodiscard]] Events drainEvents();
    [[nodiscard]] bool takeCompletion(uml::virtio::VhostUserQueueCompletion &completion);

private:
    static constexpr std::size_t capacity_ = 256;

    struct Entry {
        std::uint64_t requestId;
        uml::gpu::protocol::GpuControlHeader response;
        std::uint32_t context;
        std::uint32_t ring;
        std::uint32_t cookie;
        Clock::time_point deadline;
        bool ready = false;
        uml::platform::UniqueDescriptor syncFile{};
    };

    void armPoll(Clock::time_point now);
    void expeditePoll(Clock::time_point now);
    void stopPoll() noexcept;
    void complete(Entry &entry, uml::gpu::protocol::GpuResponse response) noexcept;

    uml::platform::UniqueDescriptor events_;
    uml::platform::UniqueDescriptor timer_;
    int scanoutFd_;
    std::vector<Entry> entries_;
    uml::gpu::FencePollDeadline pollDeadline_;
    Clock::time_point lastPoll_{};
    std::size_t pendingRenderer_ = 0;
    std::size_t busyPolls_ = 0;
    std::uint32_t nextCookie_ = 0;
    bool rendererHasWork_ = false;
};

} // namespace uml::ohos
