// SPDX-License-Identifier: GPL-2.0-or-later
#include "backend.hpp"
#include "vhost_user_device.hpp"

#include <hilog/log.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <system_error>

namespace uml::ohos {
namespace {

using namespace uml::virtio;

// A single-port Virtio console. Echoing through both queues verifies the
// descriptor chain, guest RAM mapping and notifications in both directions.
class EchoConsole final : public VhostUserDevice {
public:
    EchoConsole(int connection, uml::platform::UniqueDescriptor ready)
        : connection_(connection), ready_(std::move(ready)) {}

    const char *name() const noexcept override { return "OHOS Virtio probe"; }
    std::uint64_t features() const noexcept override { return 0; }
    std::size_t queueCount() const noexcept override { return 2; }
    std::vector<std::uint8_t> configuration() const override { return std::vector<std::uint8_t>(12); }
    void writeConfiguration(std::uint32_t, std::uint32_t, std::span<const std::uint8_t>) override {}
    void reset() noexcept override { pending_.clear(); }
    int eventDescriptor() const noexcept override { return ready_.get(); }
    void drainEventSource() override
    {
        std::uint64_t count;
        (void)read(ready_.get(), &count, sizeof(count));
    }

    VhostUserQueueResult processQueue(std::uint32_t index, std::uint64_t,
        std::span<const std::uint8_t> request, std::size_t capacity) override
    {
        if (index == 1) {
            constexpr std::string_view disconnect = "UML_VIRTIO_DROP";
            const std::string_view text(reinterpret_cast<const char *>(request.data()), request.size());
            if (text.starts_with(disconnect)) {
                OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirtio", "disconnect_requested");
                shutdown(connection_, SHUT_RDWR);
            } else {
                const auto count = std::min(request.size(), 4096 - pending_.size());
                pending_.insert(pending_.end(), request.begin(), request.begin() + count);
                // The guest can already have a receive buffer waiting. Its
                // next kick may not arrive until this one is filled.
                const std::uint64_t one = 1;
                (void)write(ready_.get(), &one, sizeof(one));
            }
            return {VhostUserQueueAction::complete, {}};
        }
        const auto count = std::min(capacity, pending_.size());
        if (count == 0)
            return {};
        std::vector<std::uint8_t> reply(pending_.begin(), pending_.begin() + count);
        pending_.erase(pending_.begin(), pending_.begin() + count);
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirtio", "echo_bytes=%{public}zu", count);
        return {VhostUserQueueAction::complete, std::move(reply)};
    }

private:
    int connection_;
    uml::platform::UniqueDescriptor ready_;
    std::vector<std::uint8_t> pending_;
};

} // namespace

std::unique_ptr<uml::virtio::VhostUserDevice> makeVirtioConsole(int connection)
{
    uml::platform::UniqueDescriptor ready(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    if (ready.get() < 0)
        throw std::system_error(errno, std::generic_category(), "creating a Virtio receive notification");
    return std::make_unique<EchoConsole>(connection, std::move(ready));
}

} // namespace uml::ohos
