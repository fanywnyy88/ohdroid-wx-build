// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "session/worker_report.hpp"

#include <cstddef>
#include <cstdint>
#include <array>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

struct TerminalMarkers {
    std::string_view ready;
    std::vector<std::string_view> progress;
};

struct TerminalRead {
    std::vector<std::uint8_t> bytes;
    std::size_t dropped{};
    bool running{};
    bool exited{};
    ShellExitReport report{};
    bool guestReady{};
    unsigned progress{};
    unsigned revision{};
};

class TerminalStream {
public:
    static constexpr std::size_t OutputLimit = 512 * 1024;
    static constexpr std::size_t ReadLimit = 24 * 1024;

    explicit TerminalStream(TerminalMarkers markers = {});
    ~TerminalStream();
    bool Running();
    // Takes ownership of both descriptors, including on failure.
    int Attach(int console, int report);
    TerminalRead Read();
    int Write(const void *bytes, std::size_t length);
    int DisconnectInput();

private:
    void Pump(int console, int report);
    void Observe(const std::uint8_t *bytes, std::size_t length);

    const TerminalMarkers markers_;
    std::mutex mutex_;
    std::thread reader_;
    std::deque<std::uint8_t> output_;
    std::size_t dropped_{};
    int console_{-1};
    bool exited_{};
    ShellExitReport report_{};
    std::array<char, 64> line_{};
    std::size_t lineLength_{};
    bool guestReady_{};
    unsigned progress_{};
    unsigned revision_{};
};
