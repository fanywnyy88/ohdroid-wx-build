// SPDX-License-Identifier: GPL-2.0-or-later
//
// Build-machine check of the AGP1 encoder against the upstream golden frames
// (tests/unit/andarium/fixtures/gamepad-golden-frames.txt of the pinned
// Kernarium checkout). The frames the host sends (CREATE, DESTROY, INPUT) and
// the headers both ends accept and reject are the contract with the guest
// relay; the guest's own frames (HELLO and later) are only parsed here.
#include "gamepad/agp1.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> parseHex(const std::string &text)
{
    std::vector<std::uint8_t> bytes;
    std::istringstream stream(text);
    std::string token;
    while (stream >> token) {
        char *end = nullptr;
        const unsigned long value = std::strtoul(token.c_str(), &end, 16);
        if (end == token.c_str() || *end != '\0' || value > 0xff)
            return {};
        bytes.push_back(static_cast<std::uint8_t>(value));
    }
    return bytes;
}

std::map<std::string, std::vector<std::uint8_t>> load(const char *path)
{
    std::ifstream file(path);
    if (!file) {
        std::fprintf(stderr, "cannot open the golden frames: %s\n", path);
        std::exit(2);
    }
    std::map<std::string, std::vector<std::uint8_t>> frames;
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#')
            continue;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        frames.emplace(line.substr(0, colon), parseHex(line.substr(colon + 1)));
    }
    return frames;
}

int failures;

void expectEqual(const std::map<std::string, std::vector<std::uint8_t>> &golden, const char *name,
    const std::vector<std::uint8_t> &actual)
{
    const auto found = golden.find(name);
    if (found == golden.end()) {
        std::fprintf(stderr, "FAIL %s: the golden frame is missing\n", name);
        ++failures;
        return;
    }
    if (found->second != actual) {
        std::fprintf(stderr, "FAIL %s: %zu bytes encoded, %zu in the golden frame\n", name,
            actual.size(), found->second.size());
        ++failures;
        return;
    }
    std::printf("PASS %s\n", name);
}

void expectDecoded(const std::map<std::string, std::vector<std::uint8_t>> &golden, const char *name,
    uml::gamepad::Frame type, std::uint16_t payloadSize)
{
    const auto found = golden.find(name);
    if (found == golden.end()) {
        std::fprintf(stderr, "FAIL %s: the golden frame is missing\n", name);
        ++failures;
        return;
    }
    uml::gamepad::Frame actualType {};
    std::uint16_t actualSize {};
    if (!uml::gamepad::decodeHeader(found->second.data(), found->second.size(), actualType, actualSize) ||
        actualType != type || actualSize != payloadSize) {
        std::fprintf(stderr, "FAIL %s: the header was not decoded as expected\n", name);
        ++failures;
        return;
    }
    std::printf("PASS %s\n", name);
}

void expectRejected(const std::map<std::string, std::vector<std::uint8_t>> &golden, const char *name)
{
    const auto found = golden.find(name);
    if (found == golden.end()) {
        std::fprintf(stderr, "FAIL %s: the golden frame is missing\n", name);
        ++failures;
        return;
    }
    uml::gamepad::Frame type {};
    std::uint16_t size {};
    if (uml::gamepad::decodeHeader(found->second.data(), found->second.size(), type, size)) {
        std::fprintf(stderr, "FAIL %s: a rejected header was accepted\n", name);
        ++failures;
        return;
    }
    std::printf("PASS %s\n", name);
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s GOLDEN_FRAMES\n", argv[0]);
        return 2;
    }
    const auto golden = load(argv[1]);

    expectEqual(golden, "destroy-slot-1", uml::gamepad::encodeDestroy(1));
    const std::uint8_t report[] = {0x01, 0x80, 0x80};
    expectEqual(golden, "input-slot-0", uml::gamepad::encodeInput(0, report, sizeof(report)));
    expectDecoded(golden, "hello", uml::gamepad::Frame::hello, 4);
    expectRejected(golden, "reject-magic");
    expectRejected(golden, "reject-type");
    expectRejected(golden, "reject-length");

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("gamepad AGP1 check passed\n");
    return 0;
}
