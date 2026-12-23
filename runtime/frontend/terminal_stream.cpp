// SPDX-License-Identifier: GPL-2.0-or-later
#include "terminal_stream.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {

ShellExitReport ReadExitReport(int fd)
{
    ShellExitReport report{};
    auto *bytes = reinterpret_cast<char *>(&report);
    std::size_t offset = 0;
    while (offset < sizeof(report)) {
        const auto count = recv(fd, bytes + offset, sizeof(report) - offset, MSG_DONTWAIT);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        offset += count;
    }
    if (offset != sizeof(report) || report.version != ShellReportVersion)
        return {ShellReportVersion, ECONNRESET, -1, 0};
    return report;
}

} // namespace

TerminalStream::TerminalStream(TerminalMarkers markers) : markers_(std::move(markers))
{
}

TerminalStream::~TerminalStream()
{
    {
        std::lock_guard lock(mutex_);
        if (console_ >= 0)
            shutdown(console_, SHUT_RDWR);
    }
    if (reader_.joinable())
        reader_.join();
}

bool TerminalStream::Running()
{
    std::lock_guard lock(mutex_);
    return console_ >= 0;
}

int TerminalStream::Attach(int console, int report)
{
    if (Running()) {
        close(console);
        close(report);
        return -EBUSY;
    }
    if (reader_.joinable())
        reader_.join();
    std::lock_guard lock(mutex_);
    output_.clear();
    dropped_ = 0;
    exited_ = false;
    report_ = {};
    lineLength_ = 0;
    guestReady_ = false;
    progress_ = 0;
    revision_ = 0;
    console_ = console;
    try {
        reader_ = std::thread(&TerminalStream::Pump, this, console, report);
    } catch (...) {
        console_ = -1;
        close(console);
        close(report);
        return -EAGAIN;
    }
    return 0;
}

void TerminalStream::Pump(int console, int report)
{
    std::array<std::uint8_t, 16384> buffer;
    for (;;) {
        const auto count = recv(console, buffer.data(), buffer.size(), 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        std::lock_guard lock(mutex_);
        Observe(buffer.data(), count);
        const auto excess = output_.size() + count > OutputLimit ? output_.size() + count - OutputLimit : 0;
        output_.erase(output_.begin(), output_.begin() + excess);
        dropped_ += excess;
        output_.insert(output_.end(), buffer.begin(), buffer.begin() + count);
    }
    const auto exitReport = ReadExitReport(report);
    close(report);
    std::lock_guard lock(mutex_);
    close(console);
    console_ = -1;
    report_ = exitReport;
    exited_ = true;
}

void TerminalStream::Observe(const std::uint8_t *bytes, std::size_t length)
{
    if (markers_.ready.empty())
        return;
    for (std::size_t i = 0; i < length; ++i) {
        const char c = bytes[i];
        if (c == '\n' || c == '\r') {
            if (lineLength_ < line_.size()) {
                std::string_view line(line_.data(), lineLength_);
                // Bash omits a line break after toggling bracketed paste.
                constexpr std::string_view pasteOn = "\x1b[?2004h", pasteOff = "\x1b[?2004l";
                while (line.substr(0, pasteOn.size()) == pasteOn || line.substr(0, pasteOff.size()) == pasteOff)
                    line.remove_prefix(pasteOn.size());
                if (line == markers_.ready)
                    guestReady_ = true;
                const auto marker = std::find(markers_.progress.begin(), markers_.progress.end(), line);
                if (guestReady_ && marker != markers_.progress.end()) {
                    progress_ = static_cast<unsigned>(marker - markers_.progress.begin() + 1);
                    ++revision_;
                }
            }
            lineLength_ = 0;
        } else if (lineLength_ < line_.size()) {
            line_[lineLength_++] = c;
        }
    }
}

TerminalRead TerminalStream::Read()
{
    std::lock_guard lock(mutex_);
    const auto end = output_.begin() + std::min(output_.size(), ReadLimit);
    TerminalRead result;
    result.bytes.assign(output_.begin(), end);
    output_.erase(output_.begin(), end);
    result.dropped = std::exchange(dropped_, 0);
    result.running = console_ >= 0 || !output_.empty();
    result.exited = exited_ && output_.empty();
    result.report = report_;
    result.guestReady = guestReady_;
    result.progress = progress_;
    result.revision = revision_;
    return result;
}

int TerminalStream::Write(const void *bytes, std::size_t length)
{
    std::lock_guard lock(mutex_);
    if (console_ < 0)
        return -ENOTCONN;
    ssize_t count;
    do {
        count = send(console_, bytes, std::min(length, ReadLimit), MSG_DONTWAIT | MSG_NOSIGNAL);
    } while (count < 0 && errno == EINTR);
    return count < 0 ? -errno : static_cast<int>(count);
}

int TerminalStream::DisconnectInput()
{
    std::lock_guard lock(mutex_);
    if (console_ < 0)
        return -ENOTCONN;
    return shutdown(console_, SHUT_WR) == 0 ? 0 : -errno;
}
