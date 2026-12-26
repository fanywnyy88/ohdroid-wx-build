// SPDX-License-Identifier: GPL-2.0-or-later
//
// The App's side of the guest's adbd, over the worker's virtio-vsock link.
// The image's adbd listens on vsock 5555; the launch turns its authorization
// prompt off because the link exists only inside this process. The sync
// service lists, pulls and pushes files, and the shell service runs commands
// such as pm install over the same guest service.

#include <napi/native_api.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <new>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

// The OHOS sysroot does not expose these two send flags in <sys/socket.h>;
// they are the Linux ABI values the worker's own sockets use.
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x4000
#endif
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x40
#endif

namespace {

constexpr std::uint32_t PacketCnxn = 0x4e584e43U; // "CNXN"
constexpr std::uint32_t PacketOkay = 0x59414b4fU; // "OKAY"
constexpr std::uint32_t PacketClse = 0x45534c43U; // "CLSE"
constexpr std::uint32_t PacketWrte = 0x45545257U; // "WRTE"
constexpr std::uint32_t PacketOpen = 0x4e45504fU; // "OPEN"
constexpr std::uint32_t PacketAuth = 0x48545541U; // "AUTH"

constexpr std::uint32_t AdbVersion = 0x01000001U;
constexpr std::uint32_t AdbMaxData = 256U * 1024U;
constexpr std::uint32_t AdbGuestPort = 5555U;
constexpr int AdbTimeoutMs = 15000;
// A shell command's stream may report progress slowly; bugreportz is the
// slowest of them.
constexpr int ShellIdleMs = 60000;
// Android may compile an APK before the install command returns its result.
constexpr int InstallIdleMs = 15 * 60 * 1000;
constexpr int OpenAttemptMs = 3000;
constexpr auto OpenRetryWindow = std::chrono::seconds(15);
constexpr std::size_t SyncChunk = 64U * 1024U;

std::uint32_t Load32(const std::uint8_t *bytes)
{
    return static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8U) |
        (static_cast<std::uint32_t>(bytes[2]) << 16U) |
        (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

void Store32(std::uint8_t *bytes, std::uint32_t value)
{
    bytes[0] = static_cast<std::uint8_t>(value);
    bytes[1] = static_cast<std::uint8_t>(value >> 8U);
    bytes[2] = static_cast<std::uint8_t>(value >> 16U);
    bytes[3] = static_cast<std::uint8_t>(value >> 24U);
}

std::uint32_t PacketChecksum(const std::uint8_t *bytes, std::size_t size)
{
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < size; ++i)
        sum += bytes[i];
    return sum;
}

int WaitFd(int fd, short events, int timeoutMs)
{
    pollfd entry{fd, events, 0};
    int result;
    do {
        result = poll(&entry, 1, timeoutMs);
    } while (result < 0 && errno == EINTR);
    if (result == 0)
        return -ETIMEDOUT;
    if (result < 0)
        return -errno;
    if ((entry.revents & (POLLERR | POLLNVAL)) != 0)
        return -EIO;
    return 0;
}

int WriteAll(int fd, const void *data, std::size_t size)
{
    const auto *bytes = static_cast<const std::uint8_t *>(data);
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t count = send(fd, bytes + sent, size - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const int error = WaitFd(fd, POLLOUT, AdbTimeoutMs);
            if (error)
                return error;
            continue;
        }
        if (count <= 0)
            return -(errno != 0 ? errno : EPIPE);
        sent += static_cast<std::size_t>(count);
    }
    return 0;
}

int ReadAll(int fd, void *data, std::size_t size, int idleTimeoutMs)
{
    auto *bytes = static_cast<std::uint8_t *>(data);
    std::size_t received = 0;
    while (received < size) {
        const ssize_t count = recv(fd, bytes + received, size - received, MSG_DONTWAIT);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const int error = WaitFd(fd, POLLIN, idleTimeoutMs);
            if (error)
                return error;
            continue;
        }
        if (count <= 0)
            return -ECONNRESET;
        received += static_cast<std::size_t>(count);
    }
    return 0;
}

struct Packet {
    std::uint32_t command = 0;
    std::uint32_t arg0 = 0;
    std::uint32_t arg1 = 0;
    std::vector<std::uint8_t> payload;
};

int SendPacket(int fd, std::uint32_t command, std::uint32_t arg0, std::uint32_t arg1,
    const void *payload, std::size_t size)
{
    std::array<std::uint8_t, 24> header{};
    Store32(header.data(), command);
    Store32(header.data() + 4, arg0);
    Store32(header.data() + 8, arg1);
    Store32(header.data() + 12, static_cast<std::uint32_t>(size));
    Store32(header.data() + 16, PacketChecksum(static_cast<const std::uint8_t *>(payload), size));
    Store32(header.data() + 20, command ^ 0xffffffffU);
    int error = WriteAll(fd, header.data(), header.size());
    if (error)
        return error;
    if (size != 0)
        error = WriteAll(fd, payload, size);
    return error;
}

int ReceivePacket(int fd, Packet &packet, int idleTimeoutMs)
{
    std::array<std::uint8_t, 24> header{};
    int error = ReadAll(fd, header.data(), header.size(), idleTimeoutMs);
    if (error)
        return error;
    packet.command = Load32(header.data());
    packet.arg0 = Load32(header.data() + 4);
    packet.arg1 = Load32(header.data() + 8);
    const std::uint32_t length = Load32(header.data() + 12);
    if (Load32(header.data() + 20) != (packet.command ^ 0xffffffffU) || length > AdbMaxData)
        return -EPROTO;
    packet.payload.resize(length);
    if (length != 0) {
        error = ReadAll(fd, packet.payload.data(), packet.payload.size(), idleTimeoutMs);
        if (error)
            return error;
    }
    return 0;
}

int ConnectGuestVsockOnce(std::uint32_t timeoutMs)
{
    void *worker = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!worker) {
        OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "OhdroidAdb", "worker not loaded: %{public}s", dlerror());
        return -ENOTCONN;
    }
    using ConnectVsock = int (*)(std::uint32_t, std::uint32_t);
    const auto connect = reinterpret_cast<ConnectVsock>(dlsym(worker, "UmlWorkerConnectVsock"));
    const int fd = connect ? connect(AdbGuestPort, timeoutMs) : -ENOTSUP;
    dlclose(worker);
    return fd;
}

/* The worker starts the vsock device with itself, the guest's driver sets
 * its queues up while the boot screen still covers the guest, and adbd's
 * vsock listener comes up among the first guest services. An open that
 * lands before either point reports ENODEV, ECONNREFUSED, ECONNRESET or no
 * answer at all; the control relay treats the same answers as a boot-window
 * condition, so this client keeps trying across the same window. */
bool RetryableOpen(int error)
{
    switch (-error) {
    case ENODEV:
    case ECONNREFUSED:
    case ECONNRESET:
    case ETIMEDOUT:
    case EAGAIN:
    case EINTR:
        return true;
    default:
        return false;
    }
}

// The byte stream of one OPEN service. Packets carry the stream's bytes; the
// stream acknowledges each write it receives and ends at CLSE.
class Stream {
public:
    Stream(int fd, std::uint32_t local, std::uint32_t remote, std::uint32_t maxData,
        int idleTimeoutMs)
        : fd_(fd), local_(local), remote_(remote),
          chunk_(std::min(maxData, static_cast<std::uint32_t>(SyncChunk))),
          idleTimeoutMs_(idleTimeoutMs)
    {
    }

    int Write(const void *data, std::size_t size)
    {
        const auto *bytes = static_cast<const std::uint8_t *>(data);
        while (size != 0) {
            const std::size_t part = std::min<std::size_t>(size, chunk_);
            const int error = SendPacket(fd_, PacketWrte, local_, remote_, bytes, part);
            if (error)
                return error;
            bytes += part;
            size -= part;
        }
        return 0;
    }

    int ReadExact(void *data, std::size_t size)
    {
        auto *bytes = static_cast<std::uint8_t *>(data);
        while (size != 0) {
            if (offset_ == buffer_.size()) {
                const int error = Fill();
                if (error)
                    return error;
                if (closed_)
                    return -ECONNRESET;
                continue;
            }
            const std::size_t part = std::min(size, buffer_.size() - offset_);
            std::memcpy(bytes, buffer_.data() + offset_, part);
            offset_ += part;
            bytes += part;
            size -= part;
        }
        return 0;
    }

    int ReadAll(std::string &output)
    {
        for (;;) {
            if (offset_ < buffer_.size()) {
                output.append(reinterpret_cast<const char *>(buffer_.data() + offset_),
                    buffer_.size() - offset_);
                offset_ = buffer_.size();
            }
            if (closed_)
                return 0;
            const int error = Fill();
            if (error)
                return error;
        }
    }

private:
    int Fill()
    {
        for (;;) {
            Packet packet;
            const int error = ReceivePacket(fd_, packet, idleTimeoutMs_);
            if (error)
                return error;
            buffer_.clear();
            offset_ = 0;
            if (packet.command == PacketWrte && packet.arg1 == local_) {
                const int ack = SendPacket(fd_, PacketOkay, local_, remote_, nullptr, 0);
                if (ack)
                    return ack;
                buffer_ = std::move(packet.payload);
                return 0;
            }
            if (packet.command == PacketClse && packet.arg1 == local_) {
                closed_ = true;
                return 0;
            }
            // OKAY for our writes, and packets of other streams, carry no
            // bytes for this one.
        }
    }

    int fd_;
    std::uint32_t local_;
    std::uint32_t remote_;
    std::uint32_t chunk_;
    int idleTimeoutMs_;
    std::vector<std::uint8_t> buffer_;
    std::size_t offset_ = 0;
    bool closed_ = false;
};

struct Entry {
    std::uint32_t mode = 0;
    std::uint32_t size = 0;
    std::uint32_t mtime = 0;
    std::string name;
};

class Adb {
public:
    ~Adb() { Close(); }

    int Connect()
    {
        if (fd_ >= 0)
            return 0;
        const auto deadline = std::chrono::steady_clock::now() + OpenRetryWindow;
        int error = -ETIMEDOUT;
        for (;;) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            const int fd = ConnectGuestVsockOnce(static_cast<std::uint32_t>(
                std::clamp<std::int64_t>(remaining, 1, OpenAttemptMs)));
            OH_LOG_Print(LOG_APP, fd >= 0 ? LOG_INFO : LOG_WARN, 0, "OhdroidAdb",
                "vsock port=%{public}u fd=%{public}d", AdbGuestPort, fd);
            if (fd >= 0) {
                fd_ = fd;
                break;
            }
            error = fd;
            if (!RetryableOpen(fd) || std::chrono::steady_clock::now() >= deadline)
                return error;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        static constexpr char banner[] = "host::";
        error = SendPacket(fd_, PacketCnxn, AdbVersion, AdbMaxData, banner, sizeof(banner) - 1);
        if (error) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "OhdroidAdb", "cnxn send err=%{public}d", error);
            return error;
        }
        for (;;) {
            Packet packet;
            error = ReceivePacket(fd_, packet, AdbTimeoutMs);
            if (error) {
                OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "OhdroidAdb", "cnxn read err=%{public}d", error);
                return error;
            }
            if (packet.command == PacketCnxn) {
                maxData_ = std::clamp(packet.arg1, 4096U, AdbMaxData);
                return 0;
            }
            if (packet.command == PacketAuth)
                return -EACCES;
            return -EPROTO;
        }
    }

    int Shell(const std::string &command, std::string &output,
        int idleTimeoutMs = ShellIdleMs)
    {
        // A command such as bugreportz can go quiet between progress lines
        // for longer than a file transfer ever does; pm install of a large
        // APK goes quiet for longer still.
        Stream stream(0, 0, 0, 0, AdbTimeoutMs);
        const int error = Open("shell:" + command, stream, idleTimeoutMs);
        if (error)
            return error;
        return stream.ReadAll(output);
    }

    int List(const std::string &path, std::vector<Entry> &entries)
    {
        Stream stream(0, 0, 0, 0, AdbTimeoutMs);
        int error = Open("sync:", stream);
        if (error)
            return error;
        std::vector<std::uint8_t> request(8 + path.size());
        std::memcpy(request.data(), "LIST", 4);
        Store32(request.data() + 4, static_cast<std::uint32_t>(path.size()));
        std::memcpy(request.data() + 8, path.data(), path.size());
        error = stream.Write(request.data(), request.size());
        if (error)
            return error;
        // v1 replies are fixed structs, not request framing: a DENT is a
        // 20-byte record plus the name, and DONE is the same struct with the
        // id alone set. FAIL is the only one shaped like a request.
        for (;;) {
            std::array<std::uint8_t, 4> idBytes{};
            error = stream.ReadExact(idBytes.data(), idBytes.size());
            if (error)
                return error;
            const std::uint32_t id = Load32(idBytes.data());
            if (id == 0x454e4f44U) { // DONE
                std::array<std::uint8_t, 16> rest{};
                return stream.ReadExact(rest.data(), rest.size());
            }
            if (id == 0x4c494146U) { // FAIL
                std::array<std::uint8_t, 4> lengthBytes{};
                error = stream.ReadExact(lengthBytes.data(), lengthBytes.size());
                if (error)
                    return error;
                const std::uint32_t length = Load32(lengthBytes.data());
                if (length > 64U * 1024U)
                    return -EPROTO;
                std::string message(length, '\0');
                if (length != 0)
                    stream.ReadExact(message.data(), message.size());
                return -ENOENT;
            }
            if (id != 0x544e4544U) // DENT
                return -EPROTO;
            std::array<std::uint8_t, 16> record{};
            error = stream.ReadExact(record.data(), record.size());
            if (error)
                return error;
            Entry entry;
            entry.mode = Load32(record.data());
            entry.size = Load32(record.data() + 4);
            entry.mtime = Load32(record.data() + 8);
            const std::uint32_t nameLength = Load32(record.data() + 12);
            if (nameLength > 4096U)
                return -EPROTO;
            entry.name.resize(nameLength);
            if (nameLength != 0) {
                error = stream.ReadExact(entry.name.data(), nameLength);
                if (error)
                    return error;
            }
            entries.push_back(std::move(entry));
        }
    }

    int Pull(const std::string &path, int outFd, std::uint64_t &bytes)
    {
        Stream stream(0, 0, 0, 0, AdbTimeoutMs);
        int error = Open("sync:", stream);
        if (error)
            return error;
        std::vector<std::uint8_t> request(8 + path.size());
        std::memcpy(request.data(), "RECV", 4);
        Store32(request.data() + 4, static_cast<std::uint32_t>(path.size()));
        std::memcpy(request.data() + 8, path.data(), path.size());
        error = stream.Write(request.data(), request.size());
        if (error)
            return error;
        for (;;) {
            std::array<std::uint8_t, 8> reply{};
            error = stream.ReadExact(reply.data(), reply.size());
            if (error)
                return error;
            const std::uint32_t id = Load32(reply.data());
            const std::uint32_t length = Load32(reply.data() + 4);
            if (id == 0x454e4f44U) // DONE
                return 0;
            if (id == 0x4c494146U) { // FAIL
                std::string message(length, '\0');
                if (length != 0)
                    stream.ReadExact(message.data(), message.size());
                return -ENOENT;
            }
            if (id != 0x41544144U) // DATA
                return -EPROTO;
            std::vector<std::uint8_t> chunk(length);
            error = stream.ReadExact(chunk.data(), chunk.size());
            if (error)
                return error;
            const std::uint8_t *cursor = chunk.data();
            std::size_t left = chunk.size();
            while (left != 0) {
                const ssize_t count = write(outFd, cursor, left);
                if (count < 0 && errno == EINTR)
                    continue;
                if (count <= 0)
                    return -EIO;
                cursor += count;
                left -= static_cast<std::size_t>(count);
                bytes += static_cast<std::uint64_t>(count);
            }
        }
    }

    // File uploads read to EOF. Rawfile installs supply a nonzero range
    // length and leave the shared descriptor's file position untouched.
    int Push(int inFd, const std::string &path, std::uint32_t mode, std::uint64_t &bytes,
        std::uint64_t offset = 0, std::uint64_t length = 0)
    {
        Stream stream(0, 0, 0, 0, AdbTimeoutMs);
        int error = Open("sync:", stream);
        if (error)
            return error;
        // The SEND request names the destination and its mode in one string:
        // "<path>,<mode in decimal>". The mode is not a separate word.
        char modeText[16];
        std::snprintf(modeText, sizeof(modeText), ",%u", mode);
        const std::string spec = path + modeText;
        std::vector<std::uint8_t> header(8 + spec.size());
        std::memcpy(header.data(), "SEND", 4);
        Store32(header.data() + 4, static_cast<std::uint32_t>(spec.size()));
        std::memcpy(header.data() + 8, spec.data(), spec.size());
        error = stream.Write(header.data(), header.size());
        if (error)
            return error;
        std::vector<std::uint8_t> chunk(SyncChunk);
        while (length == 0 || bytes < length) {
            const ssize_t count = length == 0 ? read(inFd, chunk.data(), chunk.size())
                : pread(inFd, chunk.data(), std::min<std::uint64_t>(chunk.size(), length - bytes),
                    static_cast<off_t>(offset + bytes));
            if (count < 0 && errno == EINTR)
                continue;
            if (count < 0 || (count == 0 && length != 0))
                return -EIO;
            if (count == 0)
                break;
            std::vector<std::uint8_t> frame(8);
            std::memcpy(frame.data(), "DATA", 4);
            Store32(frame.data() + 4, static_cast<std::uint32_t>(count));
            frame.insert(frame.end(), chunk.begin(), chunk.begin() + count);
            error = stream.Write(frame.data(), frame.size());
            if (error)
                return error;
            bytes += static_cast<std::uint64_t>(count);
        }
        // DONE carries the file's mtime in its second word; the streams this
        // client writes are not worth a timestamp, so zero keeps it simple.
        std::array<std::uint8_t, 8> done{};
        std::memcpy(done.data(), "DONE", 4);
        error = stream.Write(done.data(), done.size());
        if (error)
            return error;
        std::array<std::uint8_t, 8> reply{};
        error = stream.ReadExact(reply.data(), reply.size());
        if (error)
            return error;
        const std::uint32_t replyId = Load32(reply.data());
        if (replyId == 0x59414b4fU) // OKAY
            return 0;
        if (replyId == 0x4c494146U) { // FAIL
            const std::uint32_t length = Load32(reply.data() + 4);
            if (length > 64U * 1024U)
                return -EPROTO;
            std::string message(length, '\0');
            if (!message.empty())
                stream.ReadExact(message.data(), message.size());
            return -EIO;
        }
        return -EPROTO;
    }

private:
    void Close()
    {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
    }

    int Open(const std::string &service, Stream &stream, int idleTimeoutMs = AdbTimeoutMs)
    {
        const int error = Connect();
        if (error)
            return error;
        const std::uint32_t local = ++nextId_;
        int result = SendPacket(fd_, PacketOpen, local, 0, service.data(), service.size());
        if (result)
            return result;
        for (;;) {
            Packet packet;
            result = ReceivePacket(fd_, packet, AdbTimeoutMs);
            if (result)
                return result;
            if (packet.command == PacketOkay && packet.arg1 == local) {
                stream = Stream(fd_, local, packet.arg0, maxData_, idleTimeoutMs);
                return 0;
            }
            if (packet.command == PacketClse && packet.arg1 == local)
                return -ECONNREFUSED;
            if (packet.command == PacketAuth)
                return -EACCES;
        }
    }

    int fd_ = -1;
    std::uint32_t maxData_ = AdbMaxData;
    std::uint32_t nextId_ = 0;
};

enum class Kind { Shell, List, Push, Pull, Install, InstallFd };

struct Work {
    Kind kind = Kind::Shell;
    std::string first;
    std::string second;
    std::string output;
    std::uint64_t bytes = 0;
    int fd = -1;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    int error = 0;
    int idleMs = 0;
    napi_async_work work = nullptr;
    napi_deferred deferred = nullptr;
};

std::string StringArgument(napi_env env, napi_value value)
{
    std::size_t length = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok)
        return {};
    std::string text(length + 1, '\0');
    if (length != 0 && napi_get_value_string_utf8(env, value, text.data(), text.size(), &length) != napi_ok)
        return {};
    text.resize(length);
    return text;
}

std::string FormatList(const std::vector<Entry> &entries)
{
    std::string output;
    for (const auto &entry : entries) {
        if (entry.name == "." || entry.name == "..")
            continue;
        char line[64];
        std::snprintf(line, sizeof(line), "%u\t%u\t%u\t", entry.mode, entry.size, entry.mtime);
        output += line;
        output += entry.name;
        output += '\n';
    }
    return output;
}

int PushFile(Adb &adb, const std::string &local, const std::string &remote, std::uint64_t &bytes)
{
    const int fd = open(local.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return -errno;
    struct stat status {};
    int error = fstat(fd, &status) == 0 && S_ISREG(status.st_mode) ? 0 : -EINVAL;
    if (error == 0)
        error = adb.Push(fd, remote, 0644, bytes);
    close(fd);
    return error;
}

int RunWork(Work &work)
{
    Adb adb;
    int error = adb.Connect();
    if (error)
        return error;
    switch (work.kind) {
    case Kind::Shell:
        return adb.Shell(work.first, work.output,
            work.idleMs > 0 ? work.idleMs : ShellIdleMs);
    case Kind::List: {
        std::vector<Entry> entries;
        error = adb.List(work.first, entries);
        if (error == 0)
            work.output = FormatList(entries);
        return error;
    }
    case Kind::Pull: {
        const int fd = open(work.second.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0)
            return -errno;
        error = adb.Pull(work.first, fd, work.bytes);
        close(fd);
        return error;
    }
    case Kind::Push:
        return PushFile(adb, work.first, work.second, work.bytes);
    case Kind::Install: {
        constexpr const char *remote = "/data/local/tmp/ohdroid-install.apk";
        error = PushFile(adb, work.first, remote, work.bytes);
        if (error)
            return error;
        return adb.Shell(std::string("pm install -r ") + remote, work.output, InstallIdleMs);
    }
    case Kind::InstallFd: {
        constexpr const char *remote = "/data/local/tmp/ohdroid-provision.apk";
        error = adb.Push(work.fd, remote, 0644, work.bytes, work.offset, work.length);
        if (error)
            return error;
        const std::string path(remote);
        return adb.Shell("pm install -r " + path + "; rm -f " + path, work.output, InstallIdleMs);
    }
    }
    return -EINVAL;
}

void Execute(napi_env, void *data)
{
    auto *work = static_cast<Work *>(data);
    try {
        work->error = RunWork(*work);
    } catch (...) {
        work->error = -ENOMEM;
    }
    OH_LOG_Print(LOG_APP, work->error != 0 ? LOG_ERROR : LOG_INFO, 0, "OhdroidAdb",
        "op=%{public}d result=%{public}d bytes=%{public}llu", static_cast<int>(work->kind),
        work->error, static_cast<unsigned long long>(work->bytes));
}

napi_value ErrorValue(napi_env env, int error)
{
    char message[128];
    std::snprintf(message, sizeof(message), "guest adb: %s", std::strerror(-error));
    napi_value text{}, value{};
    napi_create_string_utf8(env, message, NAPI_AUTO_LENGTH, &text);
    napi_create_error(env, nullptr, text, &value);
    return value;
}

void Complete(napi_env env, napi_status status, void *data)
{
    auto *work = static_cast<Work *>(data);
    if (status == napi_ok) {
        if (work->error != 0) {
            napi_value error = ErrorValue(env, work->error);
            napi_reject_deferred(env, work->deferred, error);
        } else {
            napi_value value{};
            if (work->kind == Kind::Push || work->kind == Kind::Pull) {
                napi_create_int64(env, static_cast<std::int64_t>(work->bytes), &value);
            } else {
                napi_create_string_utf8(env, work->output.c_str(), work->output.size(), &value);
            }
            napi_resolve_deferred(env, work->deferred, value);
        }
    }
    napi_delete_async_work(env, work->work);
    delete work;
}

napi_value ErrorText(napi_env env, const char *text)
{
    napi_value message{}, value{};
    napi_create_string_utf8(env, text, NAPI_AUTO_LENGTH, &message);
    napi_create_error(env, nullptr, message, &value);
    return value;
}

napi_value Start(napi_env env, napi_callback_info info)
{
    std::size_t argc = 3;
    napi_value argv[3] = {nullptr, nullptr, nullptr};
    void *data = nullptr;
    napi_get_cb_info(env, info, &argc, argv, nullptr, &data);
    const auto kind = static_cast<Kind>(reinterpret_cast<std::intptr_t>(data));
    auto *work = new (std::nothrow) Work;
    if (!work)
        return ErrorText(env, "guest adb: out of memory");
    work->kind = kind;
    if (kind == Kind::InstallFd) {
        std::int32_t fd = -1;
        std::int64_t offset = 0;
        std::int64_t length = 0;
        if (argc < 3 ||
            napi_get_value_int32(env, argv[0], &fd) != napi_ok ||
            napi_get_value_int64(env, argv[1], &offset) != napi_ok ||
            napi_get_value_int64(env, argv[2], &length) != napi_ok ||
            fd < 0 || offset < 0 || length <= 0 || offset > INT64_MAX - length) {
            delete work;
            return ErrorText(env, "guest adb: invalid install descriptor");
        }
        work->fd = fd;
        work->offset = static_cast<std::uint64_t>(offset);
        work->length = static_cast<std::uint64_t>(length);
    } else {
        const std::size_t expected =
            (kind == Kind::Shell || kind == Kind::List || kind == Kind::Install) ? 1 : 2;
        if (argc < expected) {
            delete work;
            return ErrorText(env, "guest adb: missing argument");
        }
        work->first = StringArgument(env, argv[0]);
        if (expected == 2)
            work->second = StringArgument(env, argv[1]);
        if (work->first.empty() || (expected == 2 && work->second.empty())) {
            delete work;
            return ErrorText(env, "guest adb: empty path or command");
        }
    }
    if (kind == Kind::Shell && argc >= 2) {
        std::int64_t idle = 0;
        if (napi_get_value_int64(env, argv[1], &idle) == napi_ok && idle > 0)
            work->idleMs = idle > 1800000 ? 1800000 : static_cast<int>(idle);
    }
    napi_value promise{};
    if (napi_create_promise(env, &work->deferred, &promise) != napi_ok) {
        delete work;
        return ErrorText(env, "guest adb: cannot create the call");
    }
    napi_value name{};
    napi_create_string_utf8(env, "ohdroid.adb", NAPI_AUTO_LENGTH, &name);
    if (napi_create_async_work(env, nullptr, name, Execute, Complete, work, &work->work) != napi_ok) {
        delete work;
        return ErrorText(env, "guest adb: cannot queue the call");
    }
    napi_queue_async_work(env, work->work);
    return promise;
}

} // namespace

void RegisterAdb(napi_env env, napi_value exports)
{
    const napi_property_descriptor descriptors[] = {
        {"adbShell", nullptr, Start, nullptr, nullptr, nullptr, napi_default,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(Kind::Shell))},
        {"adbList", nullptr, Start, nullptr, nullptr, nullptr, napi_default,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(Kind::List))},
        {"adbPush", nullptr, Start, nullptr, nullptr, nullptr, napi_default,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(Kind::Push))},
        {"adbPull", nullptr, Start, nullptr, nullptr, nullptr, napi_default,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(Kind::Pull))},
        {"adbInstall", nullptr, Start, nullptr, nullptr, nullptr, napi_default,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(Kind::Install))},
        {"adbInstallFd", nullptr, Start, nullptr, nullptr, nullptr, napi_default,
            reinterpret_cast<void *>(static_cast<std::intptr_t>(Kind::InstallFd))},
    };
    napi_define_properties(env, exports, sizeof(descriptors) / sizeof(descriptors[0]), descriptors);
}
