// SPDX-License-Identifier: GPL-2.0-or-later
#include "shell_control.hpp"

#include <hilog/log.h>

#include <cerrno>
#include <mutex>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

[[clang::no_destroy]] std::mutex consoleMutex;
int consoleFd = -1;

void RelayOutput(int fd)
{
    char buffer[2048];
    std::string line;
    const auto flush = [&] {
        if (!line.empty())
            OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLConsole", "%{public}s", line.c_str());
        line.clear();
    };
    for (;;) {
        const auto count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        for (ssize_t index = 0; index < count; ++index) {
            const char value = buffer[index];
            if (value == '\n' || line.size() == 1024)
                flush();
            if (value != '\n' && value != '\r' && value != '\0')
                line.push_back(value);
        }
    }
    flush();
    std::lock_guard lock(consoleMutex);
    close(fd);
    consoleFd = -1;
}

} // namespace

int StartUmlShell(std::string_view cacheDir, ShellMode mode, std::string_view filesDir,
    int seed, std::uint64_t seedOffset, std::uint64_t seedLength)
{
    std::lock_guard lock(consoleMutex);
    if (consoleFd >= 0)
        return -EBUSY;
    int fd = -1;
    const int tid = LaunchShellThread(cacheDir, mode,
        filesDir, {seed, seedOffset, seedLength}, fd);
    if (tid < 0)
        return tid;
    try {
        std::thread(RelayOutput, fd).detach();
    } catch (...) {
        close(fd);
        return -EAGAIN;
    }
    consoleFd = fd;
    return tid;
}

int WriteUmlShell(std::string_view input)
{
    std::lock_guard lock(consoleMutex);
    if (consoleFd < 0)
        return -ENOTCONN;
    ssize_t count;
    do {
        count = send(consoleFd, input.data(), input.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    } while (count < 0 && errno == EINTR);
    return count < 0 ? -errno : static_cast<int>(count);
}
