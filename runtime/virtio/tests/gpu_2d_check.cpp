// SPDX-License-Identifier: GPL-2.0-or-later
#include "virtio/gpu_2d.hpp"
#include "display/frame_receiver.hpp"
#include "protocol.hpp"
#include "vhost_user_device.hpp"

#include <array>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

using namespace uml::gpu::protocol;
using namespace uml::virtio;
using namespace uml::ohos;

GpuControlHeader head(GpuCommand command, std::uint64_t fence = 42)
{
    return {static_cast<std::uint32_t>(command), gpuFlagFence, fence, 0, 0, {}};
}

void checkLiveResize()
{
    const int data = memfd_create("cpu-scanout-live-resize", MFD_CLOEXEC);
    assert(data >= 0 && ftruncate(data, ScanoutCapacityBytes) == 0);
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
    auto device = makeVirtioGpu2d(data, pair[0], 640, 480, 440);
    FrameReceiver receiver;
    const auto command = [&](auto encoded, GpuResponse status) {
        auto result = device->processQueue(gpuControlQueue, 0, encoded, sizeof(GpuDisplayInfo));
        assert(result.action == VhostUserQueueAction::complete);
        assert(fromBytes<GpuControlHeader>(result.response).type == static_cast<std::uint32_t>(status));
        return result.response;
    };
    const auto mode = [&] {
        return fromBytes<GpuDisplayInfo>(
            command(toBytes(head(GpuCommand::getDisplayInfo)), GpuResponse::okDisplayInfo)).modes[0];
    };
    const auto checkEdid = [&](std::uint32_t width, std::uint32_t height) {
        const auto reply = device->processQueue(gpuControlQueue, 0,
            toBytes(GpuGetEdid{head(GpuCommand::getEdid), 0, 0}), sizeof(GpuEdid));
        assert(reply.action == VhostUserQueueAction::complete);
        const auto info = fromBytes<GpuEdid>(reply.response);
        assert(info.header.type == static_cast<std::uint32_t>(GpuResponse::okEdid));
        assert(info.size == baseEdidSize);
        const auto &edid = info.edid;
        assert((edid[56] | (static_cast<unsigned>(edid[58] & 0xf0) << 4)) == width);
        assert((edid[59] | (static_cast<unsigned>(edid[61] & 0xf0) << 4)) == height);
        assert((std::accumulate(edid.begin(), edid.begin() + baseEdidSize, 0u) & 0xff) == 0);
    };
    const auto configAck = [&] {
        assert(fromBytes<GpuConfig>(device->configuration()).eventsRead == gpuEventDisplay);
        device->clearConfigChange();
        device->writeConfiguration(offsetof(GpuConfig, eventsClear), 0, toBytes(gpuEventDisplay));
    };
    const auto resize = [&](std::uint32_t width, std::uint32_t height, std::uint32_t flags = 0) {
        assert(receiver.requestResize(pair[1], {FrameChannelVersion, width, height, flags}) == 0);
        device->drainEventSource();
    };

    assert(device->features() & virtioGpuFeatureEdid);
    checkEdid(640, 480);
    assert(receiver.requestResize(pair[1], {FrameChannelVersion, 4097, 600, 0}) == -EINVAL);
    resize(800, 600);
    resize(960, 540);
    assert(device->configChangePending() && device->claimConfigChange());
    assert(mode().enabled && mode().rectangle.width == 960 && mode().rectangle.height == 540);
    checkEdid(960, 540);
    configAck();
    assert(!device->configChangePending());
    resize(960, 540);
    assert(!device->configChangePending());

    // A larger frame must cross the staging channel in full.
    const GpuRectangle expanded{0, 0, 960, 540};
    command(toBytes(GpuResourceCreate2d{head(GpuCommand::resourceCreate2d), 1, 2, 960, 540}),
        GpuResponse::okNoData);
    command(toBytes(GpuSetScanout{head(GpuCommand::setScanout), expanded, 0, 1}), GpuResponse::okNoData);
    command(toBytes(GpuResourceFlush{head(GpuCommand::resourceFlush), expanded, 1, 0}), GpuResponse::okNoData);
    FrameNotice frame{};
    assert(recv(pair[1], &frame, sizeof(frame), MSG_DONTWAIT) == sizeof(frame));
    assert(frame.kind == StagingFrame && frame.width == 960 && frame.height == 540);

    resize(600, 800, ResizeReconnect);
    assert(device->claimConfigChange() && !mode().enabled);
    configAck();
    assert(device->configChangePending() && !device->claimConfigChange());
    resize(720, 864, ResizeReconnect);
    command(toBytes(GpuSetScanout{head(GpuCommand::setScanout), {}, 0, 0}), GpuResponse::okNoData);
    assert(device->claimConfigChange());
    assert(mode().enabled && mode().rectangle.width == 720 && mode().rectangle.height == 864);
    configAck();
    assert(!device->configChangePending());
    device.reset();
    close(pair[0]);
    close(pair[1]);
    close(data);
}

int main()
{
    // Extent normalization: the zero fallback and the absolute clamp.
    static_assert(scanoutExtent(0, 0).width == ScanoutDefaultWidth &&
        scanoutExtent(0, 0).height == ScanoutDefaultHeight);
    static_assert(scanoutExtent(100, 0).height == ScanoutDefaultHeight);
    static_assert(scanoutExtent(0, 100).width == ScanoutDefaultWidth);
    static_assert(scanoutExtent(100, 200).width == 100 && scanoutExtent(100, 200).height == 200);
    static_assert(scanoutExtent(ScanoutMaxDimension + 1, 100).width == ScanoutMaxDimension);
    static_assert(scanoutExtent(100, ScanoutMaxDimension + 1).height == ScanoutMaxDimension);
    static_assert(scanoutBytes(ScanoutDefaultWidth, ScanoutDefaultHeight) == ScanoutDefaultBytes);

    // The default-extent device: an unconfigured session (zero extent) falls
    // back to the frame_channel defaults and the buffer holds exactly them.
    const int data = memfd_create("cpu-scanout-check", MFD_CLOEXEC);
    assert(data >= 0 && ftruncate(data, static_cast<off_t>(ScanoutDefaultBytes)) == 0);
    auto *memory =
        static_cast<const std::uint32_t *>(mmap(nullptr, ScanoutDefaultBytes, PROT_READ, MAP_SHARED, data, 0));
    assert(memory != MAP_FAILED);
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
    auto device = makeVirtioGpu2d(data, pair[0], 0, 0);
    assert(!(device->features() & virtioGpuFeatureEdid));
    std::array<std::uint32_t, 16> source;
    auto bytes = std::span(reinterpret_cast<std::uint8_t *>(source.data()), sizeof(source));
    device->setGuestMapper([&](std::uint64_t address, std::size_t size) -> std::span<std::uint8_t> {
        return address <= bytes.size() && size <= bytes.size() - address ? bytes.subspan(address, size) :
            std::span<std::uint8_t>{};
    });
    const auto check = [&](auto encoded, GpuResponse type) {
        auto reply = device->processQueue(gpuControlQueue, 0, encoded, sizeof(GpuDisplayInfo));
        assert(reply.action == VhostUserQueueAction::complete);
        const auto value = fromBytes<GpuControlHeader>(reply.response);
        assert(value.type == static_cast<std::uint32_t>(type) && value.fenceId == 42);
        return reply.response;
    };

    auto info = fromBytes<GpuDisplayInfo>(check(toBytes(head(GpuCommand::getDisplayInfo)), GpuResponse::okDisplayInfo));
    assert(info.modes[0].rectangle.width == 640 && info.modes[0].enabled);
    check(toBytes(GpuResourceCreate2d{head(GpuCommand::resourceCreate2d), 1, 2, 4, 4}), GpuResponse::okNoData);
    assert(device->hasResource(1) && !device->hasResource(2));
    check(toBytes(GpuAttachBacking{head(GpuCommand::resourceAttachBacking), 1, 3},
        GpuMemoryEntry{0, 13, 0}, GpuMemoryEntry{13, 21, 0}, GpuMemoryEntry{34, 30, 0}), GpuResponse::okNoData);
    const GpuRectangle area{0, 0, 4, 4};
    check(toBytes(GpuSetScanout{head(GpuCommand::setScanout), area, 0, 1}), GpuResponse::okNoData);
    const auto render = [&] {
        check(toBytes(GpuTransferToHost2d{head(GpuCommand::transferToHost2d), area, 0, 1, 0}),
            GpuResponse::okNoData);
        check(toBytes(GpuResourceFlush{head(GpuCommand::resourceFlush), area, 1, 0}), GpuResponse::okNoData);
    };
    for (std::uint32_t i = 0; i < source.size(); ++i)
        source[i] = i;
    render();
    FrameNotice notice{};
    assert(recv(pair[1], &notice, sizeof(notice), MSG_DONTWAIT) == sizeof(notice));
    assert(notice.width == 4 && notice.height == 4 && notice.sequence == 1);
    for (std::uint32_t i = 0; i < source.size(); ++i)
        assert(memory[i] == (0xff000000u | i));
    std::fill(source.begin(), source.end(), 0x010203);
    render();
    std::fill(source.begin(), source.end(), 0x123456);
    render();
    assert(recv(pair[1], &notice, sizeof(notice), MSG_DONTWAIT) == -1 && errno == EAGAIN);
    assert(memory[1] == 0xff000001u);
    std::fill(source.begin(), source.end(), 0xabcdef);
    check(toBytes(GpuTransferToHost2d{head(GpuCommand::transferToHost2d), area, 0, 1, 0}),
        GpuResponse::okNoData);
    assert(send(pair[1], &notice.sequence, sizeof(notice.sequence), 0) == sizeof(notice.sequence));
    device->drainEventSource();
    assert(recv(pair[1], &notice, sizeof(notice), MSG_DONTWAIT) == sizeof(notice) && notice.sequence == 2);
    assert(memory[1] == 0xff123456u);
    const std::uint64_t cpuSequence = notice.sequence;
    FrameReceiver receiver;
    std::array<std::uint32_t, 16> snapshot{};
    assert(receiver.setSurface(pair[1], 17, 0) == 0);
    device->drainEventSource();
    assert(device->surfaceId() == 17);
    device->notifyNativeFrame(640, 480);
    const auto receive = [&] { return receiver.receive(pair[1], memory, snapshot.data(), false); };
    assert(receive() == 0 && receiver.frame().kind == NativeFramePresented && receiver.frame().sequence == 3);
    assert(receiver.presentedFrames() == 1);
    // Every presented native frame is announced, same extent or not: the app
    // reads the announcement count as the guest's frame rate.
    device->notifyNativeFrame(640, 480);
    assert(receive() == 0 && receiver.frame().kind == NativeFramePresented && receiver.frame().sequence == 4);
    assert(receiver.presentedFrames() == 2);

    // Notices queued before the same Surface is reattached are stale and get
    // rejected one packet a receive; the count stays on accepted frames.
    device->notifyNativeFrame(1280, 720);
    assert(receiver.setSurface(pair[1], 0, 0) == 0 && receiver.setSurface(pair[1], 17, 0) == 0);
    device->drainEventSource();
    assert(device->surfaceId() == 0);
    device->drainEventSource();
    assert(device->surfaceId() == 17);
    assert(receive() == -EAGAIN && receive() == -EAGAIN && !receiver.frame().sequence);
    assert(receiver.presentedFrames() == 2);
    device->notifyNativeFrame(1280, 720);
    assert(receive() == 0 && receiver.frame().kind == NativeFramePresented && receiver.frame().width == 1280 &&
        receiver.frame().height == 720 && receiver.frame().sequence == 6);
    assert(receiver.presentedFrames() == 3);
    render();
    assert(memory[1] == 0xff123456u);
    assert(send(pair[1], &cpuSequence, sizeof(cpuSequence), 0) == sizeof(cpuSequence));
    device->drainEventSource();
    assert(receive() == 0 && receiver.frame().sequence == 7 && !receiver.frame().kind);
    assert(receiver.presentedFrames() == 4);
    assert(memory[1] == 0xffabcdefu && snapshot[1] == 0xffabcdefu);
    check(toBytes(GpuTransferToHost2d{head(GpuCommand::transferToHost2d), area, 63, 1, 0}),
        GpuResponse::errorInvalidParameter);
    check(toBytes(GpuResourceReference{head(GpuCommand::resourceUnref), 1, 0}), GpuResponse::okNoData);
    assert(!device->hasResource(1));
    check(toBytes(GpuResourceFlush{head(GpuCommand::resourceFlush), area, 1, 0}), GpuResponse::errorInvalidResource);
    check(toBytes(GpuResourceCreate2d{head(GpuCommand::resourceCreate2d), 1, 2, 4, 4}), GpuResponse::okNoData);
    device->reset();
    assert(!device->hasResource(1));
    close(data);
    close(pair[0]);
    close(pair[1]);

    // A boot-configured device (batch B): the mode reports the configured
    // extent, the buffer holds exactly it, and resources cover pad-class
    // desktop sizes while staying inside the absolute limit.
    constexpr std::uint32_t bootWidth = 800;
    constexpr std::uint32_t bootHeight = 600;
    constexpr auto bootBytes = scanoutBytes(bootWidth, bootHeight);
    const int dataBoot = memfd_create("cpu-scanout-check-boot", MFD_CLOEXEC);
    assert(dataBoot >= 0 && ftruncate(dataBoot, static_cast<off_t>(bootBytes)) == 0);
    auto *memoryBoot = static_cast<const std::uint32_t *>(mmap(nullptr, bootBytes, PROT_READ, MAP_SHARED, dataBoot, 0));
    assert(memoryBoot != MAP_FAILED);
    int pairBoot[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pairBoot) == 0);
    auto bootDevice = makeVirtioGpu2d(dataBoot, pairBoot[0], bootWidth, bootHeight);
    bootDevice->setGuestMapper([&](std::uint64_t address, std::size_t size) -> std::span<std::uint8_t> {
        return address <= bytes.size() && size <= bytes.size() - address ? bytes.subspan(address, size) :
            std::span<std::uint8_t>{};
    });
    const auto checkBoot = [&](auto encoded, GpuResponse type) {
        auto reply = bootDevice->processQueue(gpuControlQueue, 0, encoded, sizeof(GpuDisplayInfo));
        assert(reply.action == VhostUserQueueAction::complete);
        const auto value = fromBytes<GpuControlHeader>(reply.response);
        assert(value.type == static_cast<std::uint32_t>(type) && value.fenceId == 42);
        return reply.response;
    };
    auto bootInfo =
        fromBytes<GpuDisplayInfo>(checkBoot(toBytes(head(GpuCommand::getDisplayInfo)), GpuResponse::okDisplayInfo));
    assert(bootInfo.modes[0].rectangle.width == bootWidth && bootInfo.modes[0].rectangle.height == bootHeight &&
        bootInfo.modes[0].enabled);
    checkBoot(toBytes(GpuResourceCreate2d{head(GpuCommand::resourceCreate2d), 7, 2, 2800, 100}),
        GpuResponse::okNoData);
    assert(bootDevice->hasResource(7));
    // Keep multiple desktop swapchains alive at the same time.
    for (std::uint32_t id = 10; id < 19; ++id) {
        checkBoot(toBytes(GpuResourceCreate2d{head(GpuCommand::resourceCreate2d), id, 2, bootWidth, bootHeight}),
            GpuResponse::okNoData);
    }
    checkBoot(toBytes(GpuResourceCreate2d{head(GpuCommand::resourceCreate2d), 8, 2, ScanoutMaxDimension + 1, 1}),
        GpuResponse::errorInvalidParameter);
    checkBoot(toBytes(GpuResourceCreate2d{head(GpuCommand::resourceCreate2d), 9, 2, 4, 4}), GpuResponse::okNoData);
    checkBoot(toBytes(GpuAttachBacking{head(GpuCommand::resourceAttachBacking), 9, 1}, GpuMemoryEntry{0, 64, 0}),
        GpuResponse::okNoData);
    const GpuRectangle bootArea{0, 0, 4, 4};
    for (std::uint32_t i = 0; i < source.size(); ++i)
        source[i] = i;
    checkBoot(toBytes(GpuSetScanout{head(GpuCommand::setScanout), bootArea, 0, 9}), GpuResponse::okNoData);
    checkBoot(toBytes(GpuTransferToHost2d{head(GpuCommand::transferToHost2d), bootArea, 0, 9, 0}),
        GpuResponse::okNoData);
    checkBoot(toBytes(GpuResourceFlush{head(GpuCommand::resourceFlush), bootArea, 9, 0}), GpuResponse::okNoData);
    FrameNotice bootNotice{};
    assert(recv(pairBoot[1], &bootNotice, sizeof(bootNotice), MSG_DONTWAIT) == sizeof(bootNotice));
    assert(bootNotice.width == 4 && bootNotice.height == 4 && bootNotice.sequence == 1);
    for (std::uint32_t i = 0; i < source.size(); ++i)
        assert(memoryBoot[i] == (0xff000000u | i));

    // The receiver bounds staging CPU frames by its configured extent: the
    // boot-extent notice goes through, anything beyond it is a protocol
    // error, and the default extent stays bounded the same way.
    FrameReceiver bootReceiver;
    std::vector<std::uint32_t> bootSnapshot(bootWidth * bootHeight);
    bootReceiver.setExtent(bootWidth, bootHeight);
    assert(bootReceiver.setSurface(pairBoot[1], 21, 0) == 0);
    const FrameNotice fullFrame{100, FrameChannelVersion, bootWidth, bootHeight, 0};
    assert(send(pairBoot[0], &fullFrame, sizeof(fullFrame), 0) == sizeof(fullFrame));
    const auto receiveBoot = [&] {
        return bootReceiver.receive(pairBoot[1], memoryBoot, bootSnapshot.data(), false);
    };
    assert(receiveBoot() == 0 && bootReceiver.frame().width == bootWidth &&
        bootReceiver.frame().height == bootHeight);
    const FrameNotice wideFrame{101, FrameChannelVersion, bootWidth + 1, bootHeight, 0};
    assert(send(pairBoot[0], &wideFrame, sizeof(wideFrame), 0) == sizeof(wideFrame));
    assert(receiveBoot() == -EPROTO);
    const FrameNotice tallFrame{102, FrameChannelVersion, bootWidth, bootHeight + 1, 0};
    assert(send(pairBoot[0], &tallFrame, sizeof(tallFrame), 0) == sizeof(tallFrame));
    assert(receiveBoot() == -EPROTO);
    const FrameNotice obsoleteFrame{103, 2, bootWidth, bootHeight, StagingFrame};
    assert(send(pairBoot[0], &obsoleteFrame, sizeof(obsoleteFrame), 0) == sizeof(obsoleteFrame));
    assert(receiveBoot() == -EPROTO);
    const FrameNotice attachedStagingFrame{104, FrameChannelVersion, bootWidth, bootHeight, StagingFrame, 1};
    assert(send(pairBoot[0], &attachedStagingFrame, sizeof(attachedStagingFrame), 0) == sizeof(attachedStagingFrame));
    assert(receiveBoot() == -EPROTO);
    bootReceiver.setExtent(300, 200);
    const FrameNotice shrinkFrame{105, FrameChannelVersion, bootWidth, bootHeight, StagingFrame};
    assert(send(pairBoot[0], &shrinkFrame, sizeof(shrinkFrame), 0) == sizeof(shrinkFrame));
    assert(receiveBoot() == -EPROTO);
    FrameReceiver defaultReceiver;
    std::vector<std::uint32_t> defaultSnapshot(ScanoutDefaultWidth * ScanoutDefaultHeight);
    assert(defaultReceiver.setSurface(pairBoot[0], 22, 0) == 0);
    const FrameNotice overFrame{106, FrameChannelVersion, bootWidth, bootHeight, StagingFrame};
    assert(send(pairBoot[1], &overFrame, sizeof(overFrame), 0) == sizeof(overFrame));
    assert(defaultReceiver.receive(pairBoot[0], memory, defaultSnapshot.data(), false) == -EPROTO);

    checkLiveResize();
    std::puts("GPU_2D_HOST_CHECK=pass");
    munmap(const_cast<std::uint32_t *>(memory), ScanoutDefaultBytes);
    munmap(const_cast<std::uint32_t *>(memoryBoot), bootBytes);
    close(dataBoot);
    close(pairBoot[0]);
    close(pairBoot[1]);
}
