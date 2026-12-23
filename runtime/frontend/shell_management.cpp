// SPDX-License-Identifier: GPL-2.0-or-later
#include "shell_management.hpp"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

// mconsole version 2 packet layout from Kernarium 538de0d,
// darwin/device/mconsole/guest_console.cpp and Linux arch/um/drivers/mconsole.h.
struct ConsoleRequest {
    uint32_t magic = 0xcafebabe;
    uint32_t version = 2;
    uint32_t length = 0;
    char data[512]{};
};

struct ConsoleReply {
    uint32_t error;
    uint32_t more;
    uint32_t length;
    char data[512];
};

} // namespace

static int ExchangeManagementRequest(int fd, const std::string &directory, std::string_view action,
    std::string *reply)
{
    if (action.empty() || action.size() >= sizeof(ConsoleRequest::data))
        return -EINVAL;
    const sockaddr_un local{AF_UNIX, {}};
    if (bind(fd, reinterpret_cast<const sockaddr *>(&local), offsetof(sockaddr_un, sun_path)) < 0)
        return -errno;
    sockaddr_un address{AF_UNIX, {}};
    const auto path = directory + "/mconsole";
    if (path.size() >= sizeof(address.sun_path))
        return -ENAMETOOLONG;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0)
        return -errno;

    ConsoleRequest request;
    request.length = action.size();
    std::memcpy(request.data, action.data(), action.size());
    if (send(fd, &request, sizeof(request), MSG_NOSIGNAL) < 0)
        return -errno;
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(action == "trim once" ? 60 : 4);
    pollfd readable{fd, POLLIN, 0};
    for (;;) {
        auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (milliseconds <= 0)
            return -ETIMEDOUT;
        const int ready = poll(&readable, 1, static_cast<int>(milliseconds));
        if (ready == 0)
            return -ETIMEDOUT;
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        break;
    }
    ConsoleReply response{};
    const auto size = recv(fd, &response, sizeof(response), MSG_TRUNC);
    if (size < 0)
        return -errno;
    const auto received = static_cast<std::size_t>(size);
    if (received > sizeof(response) || response.length == 0 || response.length > sizeof(response.data) ||
        received != offsetof(ConsoleReply, data) + response.length || response.data[response.length - 1] != '\0' ||
        response.more != 0)
        return -EPROTO;
    const auto text = std::string_view(response.data, response.length - 1);
    if (reply)
        *reply = text;
    if (response.error)
        return -EIO;
    if ((action == "sync" && text.substr(0, 10) != "synced in ") ||
        (action.substr(0, 8) == "winsize " && text != "resized"))
        return -EPROTO;
    return 0;
}

int RequestShellManagement(const std::string &directory, std::string_view action, std::string *reply)
{
    const int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -errno;
    int result;
    try {
        result = ExchangeManagementRequest(fd, directory, action, reply);
    } catch (const std::bad_alloc &) {
        result = -ENOMEM;
    }
    close(fd);
    return result;
}
