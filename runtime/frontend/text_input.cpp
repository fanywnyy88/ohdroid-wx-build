// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_frontend.hpp"
#include "text_input_wire.h"

#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <dlfcn.h>
#include <memory>
#include <new>
#include <poll.h>
#include <sys/socket.h>
#include <system_error>
#include <thread>

namespace {

using Header = std::array<uint32_t, UML_TEXT_WORDS>;

struct Frame {
    Header header;
    std::array<char, UML_TEXT_INPUT_MAX + 1> body;
};

struct Focus {
    uint32_t id;
    bool automatic;
};

// The ArkTS thread sends complete, bounded packets to the worker. Only the
// worker touches the guest stream, so a slow guest cannot block ArkUI.
DesktopFd commands;

void CallJs(napi_env env, napi_value callback, void *, void *data)
{
    std::unique_ptr<Focus> focus(static_cast<Focus *>(data));
    if (!env || !callback)
        return;
    napi_value args[2], receiver;
    napi_create_uint32(env, focus->id, &args[0]);
    napi_get_boolean(env, focus->automatic, &args[1]);
    napi_get_undefined(env, &receiver);
    napi_call_function(env, receiver, callback, 2, args, nullptr);
}

void Publish(napi_threadsafe_function callback, uint32_t id, bool automatic)
{
    auto focus = std::unique_ptr<Focus>(new (std::nothrow) Focus{id, automatic});
    if (focus && napi_call_threadsafe_function(callback, focus.get(), napi_tsfn_nonblocking) == napi_ok)
        focus.release();
}

int Connect()
{
    void *worker = dlopen("libuml_shell_worker.so", RTLD_NOW | RTLD_NOLOAD);
    if (!worker)
        return -ENOTCONN;
    using ConnectVsock = decltype(&uml_ohos_shell_connect_vsock);
    const auto connect = reinterpret_cast<ConnectVsock>(dlsym(worker, "UmlWorkerConnectVsock"));
    const int fd = connect ? connect(UML_TEXT_INPUT_PORT, 1000) : -ENOTSUP;
    dlclose(worker);
    return fd;
}

bool Write(int fd, int command, const void *buffer, size_t size)
{
    const auto *bytes = static_cast<const char *>(buffer);
    while (size) {
        const ssize_t count = send(fd, bytes, size, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd fds[] = {{fd, POLLOUT, 0}, {command, 0, 0}};
            if (poll(fds, 2, 1000) <= 0 || fds[0].revents != POLLOUT || fds[1].revents)
                return false;
            continue;
        }
        if (count <= 0)
            return false;
        bytes += count;
        size -= static_cast<size_t>(count);
    }
    return true;
}

bool ReadFocus(int fd, Header &header, size_t &received, napi_threadsafe_function callback)
{
    const ssize_t count = recv(fd, reinterpret_cast<char *>(header.data()) + received,
        sizeof(header) - received, MSG_DONTWAIT);
    if (count < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    if (!count)
        return false;
    received += static_cast<size_t>(count);
    if (received < sizeof(header))
        return true;
    const uint32_t op = ntohl(header[UML_TEXT_OP]);
    if (ntohl(header[UML_TEXT_MAGIC]) != UML_TEXT_INPUT_MAGIC || header[UML_TEXT_LENGTH] ||
        (op != UML_TEXT_FOCUS && op != UML_TEXT_FOCUS_AUTO))
        return false;
    received = 0;
    Publish(callback, ntohl(header[UML_TEXT_CONTEXT]), op == UML_TEXT_FOCUS_AUTO);
    return true;
}

void Forward(int fd, int command, napi_threadsafe_function callback)
{
    const Header subscribe{htonl(UML_TEXT_INPUT_MAGIC), htonl(UML_TEXT_SUBSCRIBE), 0, 0};
    // Pending edits belong to the previous connection and must never replay.
    Frame frame;
    while (recv(command, &frame, sizeof(frame), MSG_DONTWAIT) > 0) {}
    if (!Write(fd, command, subscribe.data(), sizeof(subscribe)))
        return;

    Header focus{};
    size_t received = 0;
    pollfd fds[] = {{fd, POLLIN, 0}, {command, POLLIN, 0}};
    for (;;) {
        const int result = poll(fds, 2, -1);
        if (result < 0 && errno == EINTR)
            continue;
        if (result < 0 || ((fds[0].revents | fds[1].revents) & (POLLHUP | POLLERR | POLLNVAL)))
            break;
        if ((fds[0].revents & POLLIN) && !ReadFocus(fd, focus, received, callback))
            break;
        if (fds[1].revents & POLLIN) {
            const ssize_t size = recv(command, &frame, sizeof(frame), MSG_DONTWAIT);
            if (size < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            if (size <= 0 || !Write(fd, command, &frame, static_cast<size_t>(size)))
                break;
        }
    }
}

void Run(int fd, napi_threadsafe_function callback)
{
    DesktopFd command;
    command.reset(fd);
    pollfd stop{fd, 0, 0}; // HUP is delivered even when POLLIN is disabled.
    while (poll(&stop, 1, 0) == 0) {
        DesktopFd guest;
        guest.reset(Connect());
        if (poll(&stop, 1, 0) != 0)
            break;
        if (guest.get() >= 0) {
            Forward(guest.get(), fd, callback);
            Publish(callback, 0, false);
        }
        if (poll(&stop, 1, 500) != 0)
            break;
    }
    napi_release_threadsafe_function(callback, napi_tsfn_release);
}

void Stop(void *)
{
    commands.reset();
}

napi_value Start(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value arg, name;
    napi_valuetype type;
    if (napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr) != napi_ok ||
        argc != 1 || napi_typeof(env, arg, &type) != napi_ok || type != napi_function)
        return Number(env, -EINVAL);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair) < 0)
        return Number(env, -errno);
    napi_threadsafe_function callback;
    if (napi_create_string_utf8(env, "DesktopIme", NAPI_AUTO_LENGTH, &name) != napi_ok ||
        napi_create_threadsafe_function(env, arg, nullptr, name, 0, 1, nullptr, nullptr,
            nullptr, CallJs, &callback) != napi_ok) {
        close(pair[0]);
        close(pair[1]);
        return Number(env, -EIO);
    }
    napi_unref_threadsafe_function(env, callback);
    try {
        std::thread(Run, pair[1], callback).detach();
    } catch (const std::system_error &error) {
        close(pair[0]);
        close(pair[1]);
        napi_release_threadsafe_function(callback, napi_tsfn_release);
        return Number(env, -error.code().value());
    }
    commands.reset(pair[0]);
    return Number(env, 0);
}

napi_value Stop(napi_env env, napi_callback_info)
{
    Stop(nullptr);
    return Number(env, 0);
}

napi_value Send(napi_env env, napi_callback_info info)
{
    size_t argc = 4, size = 0;
    napi_value args[4];
    uint32_t context, op, count;
    Frame frame;
    if (napi_get_cb_info(env, info, &argc, args, nullptr, nullptr) != napi_ok || argc != 4 ||
        napi_get_value_uint32(env, args[0], &context) != napi_ok || !context ||
        napi_get_value_uint32(env, args[1], &op) != napi_ok ||
        op < UML_TEXT_COMMIT || op > UML_TEXT_ENTER)
        return Number(env, -EINVAL);
    if (op == UML_TEXT_COMMIT) {
        if (napi_get_value_string_utf8(env, args[2], nullptr, 0, &size) != napi_ok ||
            !size || size > UML_TEXT_INPUT_MAX ||
            napi_get_value_string_utf8(env, args[2], frame.body.data(), frame.body.size(), &size) != napi_ok)
            return Number(env, -EINVAL);
    } else {
        if (napi_get_value_uint32(env, args[3], &count) != napi_ok || !count || count > UML_TEXT_INPUT_MAX_REPEAT)
            return Number(env, -EINVAL);
        frame.body[0] = static_cast<char>(count);
        size = 1;
    }
    frame.header = {htonl(UML_TEXT_INPUT_MAGIC), htonl(op), htonl(context), htonl(size)};
    return Number(env, send(commands.get(), &frame, sizeof(frame.header) + size, MSG_NOSIGNAL) < 0 ? -errno : 0);
}

} // namespace

void ExportDesktopIme(napi_env env, napi_value exports)
{
    const napi_property_descriptor properties[] = {
        {"desktopImeStart", nullptr, Start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"desktopImeStop", nullptr, Stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"desktopImeSend", nullptr, Send, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, std::size(properties), properties);
    napi_add_env_cleanup_hook(env, Stop, nullptr);
}
