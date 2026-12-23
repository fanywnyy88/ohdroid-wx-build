// SPDX-License-Identifier: GPL-2.0-or-later
// Front-end fixture from Kernarium 538de0dddaa0af5779bfbf7bb8e12e0938c3389a,
// tests/unit/gpu/gpu_test_support.hpp (archived by prepare-source.sh).
#include "gpu_test_support.hpp"
#include "display/frame_channel.hpp"
#include "virtio/backend.hpp"
#include "virtio/gpu_2d.hpp"
#include "virtio/gpu_fences.hpp"
#include "virtio/input.hpp"
#include "virtio/input_channel.hpp"

#include <linux/input-event-codes.h>
#include <linux/virtio_input.h>
#include <sys/eventfd.h>
#include <sys/un.h>

namespace {
using namespace uml::ohos;
using namespace uml::gpu::protocol;
using namespace uml::gpu::testing;
using uml::gpu::UniqueDescriptor;
using uml::virtio::VhostUserDevice;
using uml::virtio::VhostUserQueueAction;
using uml::virtio::VhostUserQueueCompletion;
using uml::virtio::VhostUserQueueResult;
using uml::virtio::fromBytes;
using uml::virtio::toBytes;

UniqueDescriptor connectGuest(const VirtioBackend &backend, std::string_view ids)
{
    const std::string_view argument = backend.argument();
    constexpr std::string_view prefix = "virtio_uml.device=";
    require(argument.starts_with(prefix) && argument.ends_with(ids));
    const auto path = argument.substr(prefix.size(), argument.size() - prefix.size() - ids.size());
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    require(path.size() < sizeof(address.sun_path));
    std::memcpy(address.sun_path, path.data(), path.size());
    UniqueDescriptor guest(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    require(guest.get() >= 0 && connect(guest.get(), reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
    const timeval timeout{2, 0};
    require(setsockopt(guest.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
    require(getFeatures(guest.get()) & vhostFeatureProtocol);
    negotiateProtocolFeatures(guest.get(), protocolFeatureReplyAck | protocolFeatureConfig);
    return guest;
}

struct Frontend {
    UniqueDescriptor socket;
    SplitRing ring;
    QueueChannels queue;
    std::uint16_t index{};

    Frontend(const VirtioBackend &backend, std::string_view ids) : socket(connectGuest(backend, ids))
    {
        configureMemory(socket.get(), ring.descriptor());
        queue = startQueue(socket.get(), ring);
    }

    void kick(std::span<const VirtqueueDescriptor> descriptors, std::span<const std::uint16_t> heads)
    {
        ring.writeDescriptors(descriptors);
        ring.writeHeads(heads, index % 8);
        index += heads.size();
        ring.setAvailableIndex(index);
        writeKick(queue.kick);
    }

    void complete()
    {
        awaitCall(queue.call.readEnd.get());
        awaitCondition([&] { return ring.usedIndex() == index; });
    }
};

GpuControlHeader header(GpuCommand command)
{
    return {static_cast<std::uint32_t>(command), gpuFlagFence, 123, 0, 0, {}};
}

constexpr std::size_t gpuResponseOffset = 0x600;

void submitGpuCommand(Frontend &gpu, std::span<const std::uint8_t> packet)
{
    constexpr std::size_t request = 0x300;
    std::memcpy(gpu.ring.memory().data() + request, packet.data(), packet.size());
    const auto chain = requestChain(request, packet.size(), gpuResponseOffset, sizeof(GpuDisplayInfo));
    const std::array<std::uint16_t, 1> heads{0};
    gpu.kick(chain, heads);
}

void gpuCommand(Frontend &gpu, std::span<const std::uint8_t> packet, GpuResponse expected)
{
    submitGpuCommand(gpu, packet);
    gpu.complete();
    const auto reply = fromBytes<GpuControlHeader>(gpu.ring.memory().subspan(gpuResponseOffset));
    require(reply.type == static_cast<std::uint32_t>(expected) && reply.fenceId == 123);
}

class DeferredGpu final : public VhostUserDevice {
public:
    DeferredGpu(int oldSignal, int newSignal, std::atomic_uint &submissions)
        : signals_{oldSignal, newSignal}, submissions_(submissions) {}

    const char *name() const noexcept override { return "GPU reconnect test"; }
    std::uint64_t features() const noexcept override { return 0; }
    std::size_t queueCount() const noexcept override { return 1; }
    std::vector<std::uint8_t> configuration() const override { return {}; }
    void writeConfiguration(std::uint32_t, std::uint32_t, std::span<const std::uint8_t>) override {}
    void reset() noexcept override { fences_.reset(); }
    int eventDescriptor() const noexcept override { return fences_.descriptor(); }
    void drainEventSource() override { (void)fences_.drainEvents(); }
    bool takeQueueCompletion(VhostUserQueueCompletion &completion) override
    {
        return fences_.takeCompletion(completion);
    }

    VhostUserQueueResult processQueue(std::uint32_t, std::uint64_t request,
        std::span<const std::uint8_t> bytes, std::size_t) override
    {
        const auto submitted = submissions_.load(std::memory_order_relaxed);
        require(submitted < signals_.size());
        const auto response = fromBytes<GpuControlHeader>(bytes);
        uml::platform::UniqueDescriptor signal(dup(signals_[submitted]));
        require(signal.get() >= 0 && fences_.watchSyncFile(request, response, signal));
        submissions_.store(submitted + 1, std::memory_order_release);
        return {VhostUserQueueAction::defer, {}};
    }

private:
    std::array<int, 2> signals_;
    std::atomic_uint &submissions_;
    GpuFences fences_{-1};
};

void checkDeferredReconnect(const std::string &cache)
{
    const UniqueDescriptor oldSignal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    const UniqueDescriptor newSignal(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    require(oldSignal.get() >= 0 && newSignal.get() >= 0);
    std::atomic_uint submissions{};
    VirtioBackend backend;
    require(backend.start(cache.c_str(), 16, [&](int) {
        return std::make_unique<DeferredGpu>(oldSignal.get(), newSignal.get(), submissions);
    }, 0, VirtioBackend::ConnectionMode::Reconnect) == 0);

    Frontend prior(backend, ":16:0");
    auto request = header(GpuCommand::resourceFlush);
    submitGpuCommand(prior, toBytes(request));
    awaitCondition([&] { return submissions.load(std::memory_order_acquire) == 1; });
    require(prior.ring.usedIndex() == 0);
    prior.socket.reset();

    Frontend current(backend, ":16:0");
    request.fenceId++;
    submitGpuCommand(current, toBytes(request));
    awaitCondition([&] { return submissions.load(std::memory_order_acquire) == 2; });
    require(eventfd_write(oldSignal.get(), 1) == 0);
    pollfd ready{current.queue.call.readEnd.get(), POLLIN, 0};
    require(poll(&ready, 1, 50) == 0 && current.ring.usedIndex() == 0 && prior.ring.usedIndex() == 0);

    require(eventfd_write(newSignal.get(), 1) == 0);
    current.complete();
    const auto reply = fromBytes<GpuControlHeader>(current.ring.memory().subspan(gpuResponseOffset));
    require(reply.type == static_cast<std::uint32_t>(GpuResponse::okNoData) && reply.fenceId == request.fenceId);
    require(prior.ring.usedIndex() == 0);
    std::puts("GPU_DEFERRED_RECONNECT_HOST_CHECK=pass");
}

void expectInput(Frontend &device, int peer, InputReport report, std::uint16_t type, std::uint16_t code, int value)
{
    const std::array selection{static_cast<std::uint8_t>(VIRTIO_INPUT_CFG_EV_BITS), static_cast<std::uint8_t>(type)};
    const ConfigHeader config{.offset = 0, .size = selection.size(), .flags = configFlagWritable};
    sendRequestAndReadAcknowledgement(device.socket.get(), VhostRequest::setConfig, configPayload(config, selection));
    const auto bits = readConfig(device.socket.get(), 0, sizeof(virtio_input_config)).as<virtio_input_config>();
    require(code / 8 < bits.size && (bits.u.bitmap[code / 8] & (1u << (code % 8))));

    constexpr auto output = 0x300;
    const std::array buffers{
        VirtqueueDescriptor{SplitRing::guestBase + output, sizeof(virtio_input_event), descriptorWrite, 0},
        VirtqueueDescriptor{SplitRing::guestBase + output + sizeof(virtio_input_event),
            sizeof(virtio_input_event), descriptorWrite, 0}};
    const std::array<std::uint16_t, 2> heads{0, 1};
    device.kick(buffers, heads);
    require(send(peer, &report, sizeof(report), 0) == sizeof(report));
    device.complete();

    auto bytes = device.ring.memory().subspan(output);
    const auto event = fromBytes<virtio_input_event>(bytes);
    const auto sync = fromBytes<virtio_input_event>(bytes.subspan(sizeof(event)));
    require(event.type == type && event.code == code && static_cast<std::int32_t>(event.value) == value);
    require(sync.type == EV_SYN && sync.code == SYN_REPORT && sync.value == 0);
}

} // namespace

int main()
{
    uml::testing::ScratchSubdirectory directory("ulix-vhost.XXXXXX", uml::testing::socket_scratch_parent());
    const auto cache = directory.path().string();
    ScratchBacking pixels("ulix-scanout.XXXXXX", ScanoutDefaultBytes, std::source_location::current());
    int frames[2], keys[2], mouse[2];
    require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, frames) == 0);
    require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, keys) == 0);
    require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, mouse) == 0);
    {
        VirtioBackend graphics, keyboard, pointer;
        require(graphics.start(cache.c_str(), 16, [&](int) {
            return makeVirtioGpu2d(pixels.descriptor(), frames[0], ScanoutDefaultWidth, ScanoutDefaultHeight);
        },
            0, VirtioBackend::ConnectionMode::Reconnect) == 0);
        require(keyboard.start(cache.c_str(), 18, [&](int) { return makeVirtioInput(InputDevice::Keyboard, keys[0]); }, 1) == 0);
        require(pointer.start(cache.c_str(), 18, [&](int) { return makeVirtioInput(InputDevice::Mouse, mouse[0]); }, 2) == 0);
        Frontend display(graphics, ":16:0"), kbd(keyboard, ":18:1"), cursor(pointer, ":18:2");

        constexpr auto source = 0x900;
        const std::array<std::uint32_t, 2> initial{0x00123456, 0};
        std::memcpy(display.ring.memory().data() + source, initial.data(), sizeof(initial));
        const GpuRectangle area{0, 0, 2, 1};
        gpuCommand(display, toBytes(header(GpuCommand::getDisplayInfo)), GpuResponse::okDisplayInfo);
        gpuCommand(display, toBytes(GpuResourceCreate2d{header(GpuCommand::resourceCreate2d), 1, 2, 2, 1}), GpuResponse::okNoData);
        gpuCommand(display, toBytes(GpuAttachBacking{header(GpuCommand::resourceAttachBacking), 1, 1},
            GpuMemoryEntry{SplitRing::guestBase + source, sizeof(initial), 0}), GpuResponse::okNoData);
        gpuCommand(display, toBytes(GpuSetScanout{header(GpuCommand::setScanout), area, 0, 1}), GpuResponse::okNoData);
        const auto refresh = [&](Frontend &frontend) {
            gpuCommand(frontend, toBytes(GpuTransferToHost2d{header(GpuCommand::transferToHost2d), area, 0, 1, 0}),
                GpuResponse::okNoData);
            gpuCommand(frontend, toBytes(GpuResourceFlush{header(GpuCommand::resourceFlush), area, 1, 0}),
                GpuResponse::okNoData);
        };
        refresh(display);

        FrameNotice frame{};
        require(recv(frames[1], &frame, sizeof(frame), MSG_DONTWAIT) == sizeof(frame));
        require(frame.version == FrameChannelVersion && frame.width == 2 && frame.height == 1 && frame.sequence == 1);
        require(pixels.get32(0) == 0xff123456);
        const std::array<std::uint32_t, 2> moved{0, 0x00123456};
        std::memcpy(display.ring.memory().data() + source, moved.data(), sizeof(moved));
        refresh(display);
        require(pixels.get32(0) == 0xff123456 && pixels.get32(4) == 0xff000000);
        require(send(frames[1], &frame.sequence, sizeof(frame.sequence), 0) == sizeof(frame.sequence));
        pollfd ready{frames[1], POLLIN, 0};
        require(poll(&ready, 1, 2000) == 1 && (ready.revents & POLLIN));
        require(recv(frames[1], &frame, sizeof(frame), MSG_DONTWAIT) == sizeof(frame) && frame.sequence == 2);
        require(pixels.get32(0) == 0xff000000 && pixels.get32(4) == 0xff123456);
        require(send(frames[1], &frame.sequence, sizeof(frame.sequence), 0) == sizeof(frame.sequence));
        expectInput(kbd, keys[1], {InputAction::Key, KEY_A, 1}, EV_KEY, KEY_A, 1);
        expectInput(cursor, mouse[1], {InputAction::Motion, 0, -7}, EV_REL, REL_Y, -7);

        display.socket.reset();
        Frontend reconnected(graphics, ":16:0");
        gpuCommand(reconnected, toBytes(GpuSetScanout{header(GpuCommand::setScanout), area, 0, 1}),
            GpuResponse::errorInvalidResource);
        gpuCommand(reconnected, toBytes(GpuResourceCreate2d{header(GpuCommand::resourceCreate2d), 1, 2, 2, 1}),
            GpuResponse::okNoData);
        std::memcpy(reconnected.ring.memory().data() + source, initial.data(), sizeof(initial));
        gpuCommand(reconnected, toBytes(GpuAttachBacking{header(GpuCommand::resourceAttachBacking), 1, 1},
            GpuMemoryEntry{SplitRing::guestBase + source, sizeof(initial), 0}), GpuResponse::okNoData);
        gpuCommand(reconnected, toBytes(GpuSetScanout{header(GpuCommand::setScanout), area, 0, 1}),
            GpuResponse::okNoData);
        refresh(reconnected);
        require(poll(&ready, 1, 2000) == 1 && (ready.revents & POLLIN));
        require(recv(frames[1], &frame, sizeof(frame), MSG_DONTWAIT) == sizeof(frame) && frame.sequence == 3);
        require(pixels.get32(0) == 0xff123456 && pixels.get32(4) == 0xff000000);
    }
    for (int fd : {frames[0], frames[1], keys[0], keys[1], mouse[0], mouse[1]})
        close(fd);
    checkDeferredReconnect(cache);
    require(std::filesystem::is_empty(directory.path()));
    std::puts("VIRTIO_TRANSPORT_HOST_CHECK=pass");
}
