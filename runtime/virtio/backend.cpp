// SPDX-License-Identifier: GPL-2.0-or-later
#include "backend.hpp"
#include "platform/guest_timer_mask.hpp"
#include "vhost_user_server.hpp"

#include <hilog/log.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <system_error>

namespace uml::ohos {

int VirtioBackend::start(const char *cacheDir, std::uint32_t deviceId, DeviceFactory factory, int platformId,
    ConnectionMode mode)
{
    std::string directory = std::string(cacheDir) + "/vp-XXXXXX";
    if (!mkdtemp(directory.data()))
        return errno;
    socketDirectory_ = std::move(directory);
    socket_ = socketDirectory_ + "/device";
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (socket_.size() >= sizeof(address.sun_path))
        return ENAMETOOLONG;
    std::memcpy(address.sun_path, socket_.c_str(), socket_.size() + 1);
    listener_.reset(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (listener_.get() < 0 ||
        bind(listener_.get(), reinterpret_cast<const sockaddr *>(&address),
            offsetof(sockaddr_un, sun_path) + socket_.size() + 1) < 0 ||
        listen(listener_.get(), 1) < 0)
        return errno;
    wake_.reset(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    if (wake_.get() < 0)
        return errno;

    argument_ = "virtio_uml.device=" + socket_ + ":" + std::to_string(deviceId) + ":" + std::to_string(platformId);
    factory_ = std::move(factory);
    try {
        const uml::platform::ScopedGuestTimerBlock timer("starting Virtio backend");
        worker_ = std::thread(&VirtioBackend::serve, this, mode);
    } catch (const std::system_error &error) {
        return error.code().value();
    }
    return 0;
}

VirtioBackend::~VirtioBackend()
{
    if (worker_.joinable()) {
        stopping_.store(true, std::memory_order_release);
        const std::uint64_t one = 1;
        (void)write(wake_.get(), &one, sizeof(one));
        worker_.join();
    }
    if (!socket_.empty())
        unlink(socket_.c_str());
    if (!socketDirectory_.empty()) {
        const int result = rmdir(socketDirectory_.c_str());
        OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirtio", "backend_cleaned=%{public}d", result == 0);
    }
}

void VirtioBackend::serve(ConnectionMode mode) noexcept
{
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &blocked, nullptr) != 0)
        return;
    std::array<pollfd, 2> sources{{{listener_.get(), POLLIN, 0}, {wake_.get(), POLLIN, 0}}};
    try {
        std::optional<uml::gpu::VhostUserServer> server;
        while (!stopping_.load(std::memory_order_acquire)) {
            const int ready = poll(sources.data(), sources.size(), -1);
            if (ready < 0 && errno == EINTR)
                continue;
            if (ready <= 0 || !(sources[0].revents & POLLIN) || stopping_.load(std::memory_order_acquire))
                return;

            uml::platform::UniqueDescriptor connection(
                accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
            if (connection.get() < 0) {
                if (errno == EINTR || errno == EAGAIN)
                    continue;
                return;
            }
            // The server resets guest state on disconnect. Reuse the GPU device
            // so its publisher retains the app's Surface and frame sequence.
            if (!server)
                server.emplace(factory_(connection.get()));
            server->runConnected(connection.release(), stopping_);
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLVirtio", "backend_disconnected");
            if (mode == ConnectionMode::Single)
                return;
        }
    } catch (const std::exception &error) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLVirtio", "backend_error=%{public}s", error.what());
    }
}

} // namespace uml::ohos
