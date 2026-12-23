// SPDX-License-Identifier: GPL-2.0-or-later
//
// The AGP1 wire between the host application and the guest's gamepad relay
// (vsock 5558). The relay listens; the host connects from the host CID. Every
// frame is an 8-byte header (the magic "AGP1", a little-endian u16 type and
// payload length of at most 4400) and the payload. The identity, the HID
// report descriptor and the meaning of every report belong to the host.
//
// The golden frames of the upstream contract are
// tests/unit/andarium/fixtures/gamepad-golden-frames.txt.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace uml::gamepad {

constexpr std::uint32_t port = 5558;
constexpr std::size_t headerSize = 8;
constexpr std::size_t maximumPayload = 4400;
constexpr std::size_t slotCount = 8;
constexpr std::uint16_t protocolVersion = 1;
constexpr std::size_t nameSize = 128;
constexpr std::size_t uniqSize = 64;

enum class Frame : std::uint16_t {
    create = 1,
    destroy = 2,
    input = 3,
    getReportReply = 4,
    setReportReply = 5,
    hello = 16,
    created = 17,
    event = 18,
    output = 19,
    getReport = 20,
    setReport = 21,
};

// One controller as the guest's uhid device sees it.
struct Identity {
    std::uint16_t bus {};
    std::uint32_t vendor {};
    std::uint32_t product {};
    std::uint32_t version {};
    std::uint32_t country {};
    std::string name;
    std::string uniq;
};

// The header and payload of one frame, or empty when the payload is over the
// limit.
std::vector<std::uint8_t> encodeFrame(Frame type, const std::uint8_t *payload, std::size_t size);

// CREATE and DESTROY, host to guest.
std::vector<std::uint8_t> encodeCreate(std::uint8_t slot, const Identity &identity,
    const std::uint8_t *descriptor, std::size_t descriptorSize);
std::vector<std::uint8_t> encodeDestroy(std::uint8_t slot);

// INPUT, host to guest: the slot, then the report with its report ID.
std::vector<std::uint8_t> encodeInput(std::uint8_t slot, const std::uint8_t *report, std::size_t size);

// Reads a frame header. Returns false for a foreign magic, an unknown type or
// a payload length over the limit; the connection ends on any of them.
bool decodeHeader(const std::uint8_t *bytes, std::size_t size, Frame &type, std::uint16_t &payloadSize);

} // namespace uml::gamepad
