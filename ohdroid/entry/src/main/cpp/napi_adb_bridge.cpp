// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network, as Andarium's Developer toggle offers it: a TCP
// listener on the device's network addresses whose every accepted connection
// is joined to a fresh stream to the guest's adbd over the worker's
// virtio-vsock link. The bridge copies bytes and understands none of them,
// so the guest's adbd runs the protocol itself. Its lifetime is one session;
// the App closes it when the toggle goes off or the guest stops.

#include <napi/native_api.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <hilog/log.h>
#include <netinet/in.h>
#include <mutex>
#include <new>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

// The OHOS sysroot does not expose this send flag; it is the Linux ABI value
// the worker's own sockets use.
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x4000
#endif

namespace {

constexpr std::uint16_t BridgePort = 5555;
constexpr std::uint32_t GuestPort = 5555;
constexpr int MaximumPeers = 8;
constexpr std::size_t RelayChunk = 64U * 1024U;

int ConnectGuest()
{
    void *worker = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!worker) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "OhdroidAdb", "bridge: worker not loaded: %{public}s",
            dlerror());
        return -ENOTCONN;
    }
    using ConnectVsock = int (*)(std::uint32_t, std::uint32_t);
    const auto connect = reinterpret_cast<ConnectVsock>(dlsym(worker, "UmlWorkerConnectVsock"));
    const int fd = connect ? connect(GuestPort, 5000) : -ENOTSUP;
    dlclose(worker);
    return fd;
}

struct Link {
    int peer = -1;
    int guest = -1;
};

std::mutex stateLock;
int listenerFd = -1;
bool bridgeRunning = false;
int livePeers = 0;
std::vector<Link *> liveLinks;
std::thread acceptThread;

// One block from `source` to `sink`: 1 after bytes, 0 at end of stream, -1
// when either end failed. A blocking send holds the caller until the sink
// takes the block, so a slow side pushes back through the socket buffers.
int CopyBlock(int source, int sink, std::vector<std::uint8_t> &buffer)
{
    ssize_t count;
    do {
        count = recv(source, buffer.data(), buffer.size(), 0);
    } while (count < 0 && errno == EINTR);
    if (count == 0)
        return 0;
    if (count < 0)
        return -1;
    std::size_t sent = 0;
    while (sent < static_cast<std::size_t>(count)) {
        const ssize_t part = send(sink, buffer.data() + sent,
            static_cast<std::size_t>(count) - sent, MSG_NOSIGNAL);
        if (part < 0 && errno == EINTR)
            continue;
        if (part <= 0)
            return -1;
        sent += static_cast<std::size_t>(part);
    }
    return 1;
}

// A client and the guest stream it drives, until both directions are over.
// End of stream on one side passes on as a half close; a failed side ends
// the pair.
void Relay(Link &link)
{
    std::vector<std::uint8_t> buffer(RelayChunk);
    bool peerReads = true;
    bool guestReads = true;
    while (peerReads || guestReads) {
        pollfd fds[2] = {};
        int peerIndex = -1;
        int guestIndex = -1;
        nfds_t count = 0;
        if (peerReads) {
            peerIndex = static_cast<int>(count);
            fds[count++] = {link.peer, POLLIN, 0};
        }
        if (guestReads) {
            guestIndex = static_cast<int>(count);
            fds[count++] = {link.guest, POLLIN, 0};
        }
        int ready;
        do {
            ready = poll(fds, count, -1);
        } while (ready < 0 && errno == EINTR);
        if (ready <= 0)
            return;
        if (peerIndex >= 0 && fds[peerIndex].revents != 0) {
            const int result = CopyBlock(link.peer, link.guest, buffer);
            if (result < 0)
                return;
            if (result == 0) {
                peerReads = false;
                shutdown(link.guest, SHUT_WR);
            }
        }
        if (guestIndex >= 0 && fds[guestIndex].revents != 0) {
            const int result = CopyBlock(link.guest, link.peer, buffer);
            if (result < 0)
                return;
            if (result == 0) {
                guestReads = false;
                shutdown(link.peer, SHUT_WR);
            }
        }
    }
}

void ServeAccepted(int peer)
{
    {
        const std::lock_guard lock(stateLock);
        if (!bridgeRunning) {
            close(peer);
            return;
        }
        ++livePeers; // reserved while the guest stream opens
    }
    const int guest = ConnectGuest();
    auto *link = guest >= 0 ? new (std::nothrow) Link{peer, guest} : nullptr;
    {
        const std::lock_guard lock(stateLock);
        if (link != nullptr && bridgeRunning) {
            liveLinks.push_back(link);
        } else {
            if (link != nullptr) {
                close(link->peer);
                close(link->guest);
            } else {
                close(peer);
                if (guest >= 0)
                    close(guest);
            }
            --livePeers;
            delete link;
            return;
        }
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidAdb", "bridge peer joined guest fd=%{public}d", guest);
    Relay(*link);
    {
        const std::lock_guard lock(stateLock);
        liveLinks.erase(std::remove(liveLinks.begin(), liveLinks.end(), link), liveLinks.end());
        --livePeers;
    }
    close(link->peer);
    close(link->guest);
    delete link;
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidAdb", "bridge peer left");
}

void AcceptLoop()
{
    for (;;) {
        sockaddr_in address {};
        socklen_t length = sizeof(address);
        int listener;
        {
            const std::lock_guard lock(stateLock);
            if (!bridgeRunning)
                return;
            listener = listenerFd;
        }
        const int peer = accept(listener, reinterpret_cast<sockaddr *>(&address), &length);
        if (peer < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        {
            const std::lock_guard lock(stateLock);
            if (!bridgeRunning || livePeers >= MaximumPeers) {
                close(peer);
                continue;
            }
        }
        try {
            std::thread(ServeAccepted, peer).detach();
        } catch (...) {
            close(peer);
        }
    }
}

// 0, or a negative errno: EADDRINUSE when another listener holds the port.
int BridgeStart()
{
    const std::lock_guard lock(stateLock);
    if (bridgeRunning)
        return 0;
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;
    const int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(BridgePort);
    if (bind(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) < 0) {
        const int error = errno;
        close(fd);
        return -error;
    }
    if (listen(fd, MaximumPeers) < 0) {
        const int error = errno;
        close(fd);
        return -error;
    }
    listenerFd = fd;
    bridgeRunning = true;
    try {
        acceptThread = std::thread(AcceptLoop);
    } catch (...) {
        bridgeRunning = false;
        listenerFd = -1;
        close(fd);
        return -ENOMEM;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidAdb", "bridge listening on %{public}u", BridgePort);
    return 0;
}

void BridgeStop()
{
    int listener;
    {
        const std::lock_guard lock(stateLock);
        if (!bridgeRunning)
            return;
        bridgeRunning = false;
        listener = listenerFd;
        // Held while the sockets end so a relay thread cannot free its link
        // between the copy and the shutdown.
        for (Link *link : liveLinks) {
            shutdown(link->peer, SHUT_RDWR);
            shutdown(link->guest, SHUT_RDWR);
        }
    }
    shutdown(listener, SHUT_RDWR);
    if (acceptThread.joinable())
        acceptThread.join();
    close(listener);
    {
        const std::lock_guard lock(stateLock);
        listenerFd = -1;
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "OhdroidAdb", "bridge stopped");
}

napi_value Start(napi_env env, napi_callback_info)
{
    const int error = BridgeStart();
    if (error != 0) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "OhdroidAdb", "bridge start error=%{public}d", error);
    }
    napi_value value{};
    napi_create_int32(env, error, &value);
    return value;
}

napi_value Stop(napi_env env, napi_callback_info)
{
    BridgeStop();
    napi_value value{};
    napi_get_undefined(env, &value);
    return value;
}

} // namespace

void RegisterAdbBridge(napi_env env, napi_value exports)
{
    const napi_property_descriptor descriptors[] = {
        {"adbBridgeStart", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"adbBridgeStop", nullptr, Stop, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
}
