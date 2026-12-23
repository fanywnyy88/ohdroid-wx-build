// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string>

class DiskImage {
public:
    DiskImage() = default;
    ~DiskImage();
    DiskImage(const DiskImage &) = delete;
    DiskImage &operator=(const DiskImage &) = delete;

    int Prepare(const char *directory, const char *name, int seed, std::uint64_t offset,
        std::uint64_t length, std::uint64_t size, std::uint64_t legacySize = 0);
    int UseExisting(const char *directory, const char *name, std::uint64_t minimum, std::uint64_t maximum);
    int Reset(const char *directory, const char *name);
    bool NeedsFilesystemGrow() const { return needsFilesystemGrow_; }

    std::string path;

private:
    int Lock(const char *directory, const char *name);
    int lockFd_{-1};
    bool needsFilesystemGrow_{false};
};
