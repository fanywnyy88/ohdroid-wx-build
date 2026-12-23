// SPDX-License-Identifier: GPL-2.0-or-later
#include "terminal_stream.hpp"

#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

static void send_all(int fd, const void *data, std::size_t length)
{
    const auto *bytes = static_cast<const std::uint8_t *>(data);
    while (length) {
        const auto count = send(fd, bytes, length, 0);
        assert(count > 0);
        bytes += count;
        length -= count;
    }
}

int main()
{
    TerminalStream stream({"ULIX_GUEST_READY", {
        "ULIX_XFCE_STARTING", "ULIX_XFCE_READY", "ULIX_XFCE_START_FAILED", "ULIX_XFCE_ENDED",
    }});
    int console[2], report[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, console) == 0);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, report) == 0);
    assert(stream.Attach(console[0], report[0]) == 0);

    const std::array<std::uint8_t, 10> bytes = {0x1b, '[', '2', 'J', '\r', 0, 0xe4, 0xb8, 0xad, '\n'};
    assert(stream.Write(bytes.data(), bytes.size()) == static_cast<int>(bytes.size()));
    std::array<std::uint8_t, bytes.size()> received{};
    assert(recv(console[1], received.data(), received.size(), MSG_WAITALL) == static_cast<int>(received.size()));
    assert(received == bytes);
    send_all(console[1], bytes.data(), 7);
    send_all(console[1], bytes.data() + 7, bytes.size() - 7);
    const std::string_view before = "ULIX_XFCE_ENDED\nULIX_GUEST_";
    // The marker before the ready line is ignored; STARTING, START_FAILED and
    // READY then raise the revision three times, leaving READY (2) current.
    const std::string_view after = "READY\r\n\x1b[?2004l\rULIX_XFCE_STARTING\r\n"
        "\x1b[?2004lULIX_XFCE_START_FAILED\nULIX_XFCE_READY\n";
    send_all(console[1], before.data(), before.size());
    send_all(console[1], after.data(), after.size());
    const ShellExitReport clean{ShellReportVersion, 0, 0, 1};
    send_all(report[1], &clean, sizeof(clean));
    close(report[1]);
    close(console[1]);

    std::vector<std::uint8_t> output;
    TerminalRead state;
    do {
        state = stream.Read();
        output.insert(output.end(), state.bytes.begin(), state.bytes.end());
        assert(state.dropped == 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (!state.exited);
    auto expected = std::vector<std::uint8_t>(bytes.begin(), bytes.end());
    expected.insert(expected.end(), before.begin(), before.end());
    expected.insert(expected.end(), after.begin(), after.end());
    assert(output == expected);
    assert(state.guestReady && state.progress == 2);
    assert(state.revision == 3);
    assert(state.report.error == 0 && state.report.entry == 0 && state.report.shutdown == 1);

    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, console) == 0);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, report) == 0);
    assert(stream.Attach(console[0], report[0]) == 0);
    constexpr std::size_t Extra = 32768;
    const std::vector<std::uint8_t> burst(TerminalStream::OutputLimit + Extra, 0x7f);
    send_all(console[1], burst.data(), burst.size());
    close(report[1]);
    close(console[1]);
    while (stream.Running())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::size_t size = 0, dropped = 0;
    do {
        state = stream.Read();
        size += state.bytes.size();
        dropped += state.dropped;
    } while (!state.exited);
    assert(size == TerminalStream::OutputLimit && dropped == Extra);
    assert(state.report.error == ECONNRESET);
    assert(!state.guestReady && state.progress == 0);
    assert(state.revision == 0);
    assert(stream.Write(bytes.data(), bytes.size()) == -ENOTCONN);
}
