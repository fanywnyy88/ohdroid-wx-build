// SPDX-License-Identifier: GPL-2.0-or-later
#include "gamepad/agp1.hpp"

#include <algorithm>
#include <cstring>

namespace uml::gamepad {
namespace {

void store16(std::uint8_t *bytes, std::uint16_t value)
{
    bytes[0] = static_cast<std::uint8_t>(value);
    bytes[1] = static_cast<std::uint8_t>(value >> 8U);
}

void store32(std::uint8_t *bytes, std::uint32_t value)
{
    for (int index = 0; index < 4; ++index)
        bytes[index] = static_cast<std::uint8_t>(value >> (index * 8));
}

std::uint16_t load16(const std::uint8_t *bytes)
{
    return static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8U));
}

} // namespace

std::vector<std::uint8_t> encodeFrame(Frame type, const std::uint8_t *payload, std::size_t size)
{
    if (size > maximumPayload)
        return {};
    std::vector<std::uint8_t> frame(headerSize + size);
    std::memcpy(frame.data(), "AGP1", 4);
    store16(frame.data() + 4, static_cast<std::uint16_t>(type));
    store16(frame.data() + 6, static_cast<std::uint16_t>(size));
    if (size != 0)
        std::memcpy(frame.data() + headerSize, payload, size);
    return frame;
}

std::vector<std::uint8_t> encodeCreate(std::uint8_t slot, const Identity &identity,
    const std::uint8_t *descriptor, std::size_t descriptorSize)
{
    if (descriptorSize == 0 || descriptorSize > 4096)
        return {};
    // slot, flags, bus, vendor, product, version, country, name, uniq, then
    // the descriptor length and the descriptor.
    std::vector<std::uint8_t> frame(headerSize + 214 + descriptorSize);
    std::uint8_t *payload = frame.data() + headerSize;
    payload[0] = slot;
    store16(payload + 2, identity.bus);
    store32(payload + 4, identity.vendor);
    store32(payload + 8, identity.product);
    store32(payload + 12, identity.version);
    store32(payload + 16, identity.country);
    std::memcpy(payload + 20, identity.name.data(), std::min(identity.name.size(), nameSize - 1));
    std::memcpy(payload + 20 + nameSize, identity.uniq.data(), std::min(identity.uniq.size(), uniqSize - 1));
    store16(payload + 20 + nameSize + uniqSize, static_cast<std::uint16_t>(descriptorSize));
    std::memcpy(payload + 20 + nameSize + uniqSize + 2, descriptor, descriptorSize);
    std::memcpy(frame.data(), "AGP1", 4);
    store16(frame.data() + 4, static_cast<std::uint16_t>(Frame::create));
    store16(frame.data() + 6, static_cast<std::uint16_t>(214 + descriptorSize));
    return frame;
}

std::vector<std::uint8_t> encodeDestroy(std::uint8_t slot)
{
    const std::uint8_t payload[4] = {slot, 0, 0, 0};
    return encodeFrame(Frame::destroy, payload, sizeof(payload));
}

std::vector<std::uint8_t> encodeInput(std::uint8_t slot, const std::uint8_t *report, std::size_t size)
{
    if (size == 0 || size > 4096)
        return {};
    std::vector<std::uint8_t> payload(4 + size);
    payload[0] = slot;
    store16(payload.data() + 2, static_cast<std::uint16_t>(size));
    std::memcpy(payload.data() + 4, report, size);
    return encodeFrame(Frame::input, payload.data(), payload.size());
}

bool decodeHeader(const std::uint8_t *bytes, std::size_t size, Frame &type, std::uint16_t &payloadSize)
{
    if (size < headerSize || std::memcmp(bytes, "AGP1", 4) != 0)
        return false;
    const std::uint16_t raw = load16(bytes + 4);
    if (raw < static_cast<std::uint16_t>(Frame::create) ||
        raw > static_cast<std::uint16_t>(Frame::setReport))
        return false;
    payloadSize = load16(bytes + 6);
    if (payloadSize > maximumPayload)
        return false;
    type = static_cast<Frame>(raw);
    return true;
}

} // namespace uml::gamepad
