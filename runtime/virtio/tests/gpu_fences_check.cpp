// SPDX-License-Identifier: GPL-2.0-or-later
#include "virtio/gpu_fences.hpp"

#include <cassert>
#include <cstdio>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>

using namespace uml::gpu::protocol;
using namespace uml::virtio;
using uml::ohos::GpuFences;
using uml::platform::UniqueDescriptor;

int main()
{
    int frames[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, frames) == 0);
    const UniqueDescriptor scanout(frames[0]), ack(frames[1]);
    GpuFences fences(scanout.get());
    const auto start = GpuFences::Clock::now();
    VhostUserQueueCompletion completion{};
    const auto submit = [&](std::uint64_t request, std::uint32_t context, std::uint32_t ring) {
        const GpuControlHeader reply{static_cast<std::uint32_t>(GpuResponse::okNoData),
            gpuFlagFence | gpuFlagInfoRingIndex, request + 100, context, static_cast<std::uint8_t>(ring), {}};
        return fences.add(request, reply, context, ring, start);
    };
    const auto expect = [&](std::uint64_t request, std::uint32_t ring, GpuResponse status) {
        assert(fences.takeCompletion(completion));
        const auto header = fromBytes<GpuControlHeader>(completion.response);
        assert(completion.requestId == request && header.fenceId == request + 100 &&
            header.ringIndex == ring && header.flags == (gpuFlagFence | gpuFlagInfoRingIndex) &&
            header.type == static_cast<std::uint32_t>(status));
    };

    const auto first = submit(5, 0, 0);
    const auto secondRing = submit(6, 2, 1);
    const auto third = submit(7, 0, 0);
    (void)submit(8, 2, 0);
    fences.retire(6, 0, third);
    assert(!fences.takeCompletion(completion));

    pollfd readiness{fences.descriptor(), POLLIN, 0};
    assert(poll(&readiness, 1, 100) == 1 && fences.drainEvents().timer);
    assert(write(ack.get(), "a", 1) == 1 && poll(&readiness, 1, 100) == 1 && fences.drainEvents().scanout);
    char discard;
    assert(read(scanout.get(), &discard, 1) == 1);

    fences.retire(2, 1, secondRing);
    expect(6, 1, GpuResponse::okNoData);
    fences.retire(0, 0, third);
    expect(5, 0, GpuResponse::okNoData);
    expect(7, 0, GpuResponse::okNoData);
    fences.retire(0, 0, first);
    assert(!fences.takeCompletion(completion));
    fences.forgetContext(2);
    expect(8, 0, GpuResponse::errorInvalidContext);
    assert(poll(&readiness, 1, 0) == 0);

    const auto failed = submit(9, 2, 0);
    fences.fail(failed);
    expect(9, 0, GpuResponse::errorUnspecified);
    (void)submit(10, 2, 0);
    assert(fences.expire(start + std::chrono::seconds(16)) == 1);
    assert(fences.expire(start + std::chrono::seconds(16)) == 0);
    expect(10, 0, GpuResponse::errorUnspecified);

    const UniqueDescriptor gpuSignal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    UniqueDescriptor gpuCopy(dup(gpuSignal.get()));
    const GpuControlHeader scanoutReply{static_cast<std::uint32_t>(GpuResponse::okNoData),
        gpuFlagFence | gpuFlagInfoRingIndex, 111, 0, 0, {}};
    assert(gpuSignal.get() >= 0 && gpuCopy.get() >= 0);
    assert(fences.watchSyncFile(11, scanoutReply, gpuCopy) && gpuCopy.get() == -1);
    const auto rendered = submit(12, 0, 0);
    fences.retire(0, 0, rendered);
    assert(fences.expire(start + std::chrono::seconds(16)) == 0);
    expect(12, 0, GpuResponse::okNoData);
    assert(!fences.takeCompletion(completion) && poll(&readiness, 1, 0) == 0);
    assert(eventfd_write(gpuSignal.get(), 1) == 0 && poll(&readiness, 1, 100) == 1);
    assert(!fences.drainEvents().timer);
    expect(11, 0, GpuResponse::okNoData);
    assert(poll(&readiness, 1, 0) == 0);

    UniqueDescriptor resetCopy(dup(gpuSignal.get()));
    assert(fences.watchSyncFile(11, scanoutReply, resetCopy));
    for (std::uint64_t request = 1; !fences.full(); ++request)
        (void)submit(request, 0, 0);
    fences.reset();
    assert(!fences.full() && !fences.takeCompletion(completion) && poll(&readiness, 1, 0) == 0);
    std::puts("GPU_ASYNC_FENCE_HOST_CHECK=pass");
}
