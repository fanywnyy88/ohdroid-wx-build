// SPDX-License-Identifier: GPL-2.0-or-later
#include "disk_image.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

namespace {

// The r28 data disk is a GPT disk whose userdata partition fills the disk up
// to a trailing 1 MiB. The seed the app carries is the same disk at its
// minimum capacity; a larger capacity rewrites the partition table and lets
// the guest grow its filesystem at the next boot.
constexpr std::uint64_t SectorSize = 512;
constexpr std::uint64_t UserdataStartSector = (64ULL << 20) / SectorSize;
// The layout keeps 1 MiB after the userdata partition for the backup GPT.
constexpr std::uint64_t DataTrailingFreeSectors = (1ULL << 20) / SectorSize;
constexpr std::size_t GptHeaderSize = 92;
constexpr std::size_t GptEntryNameOffset = 56;

int SyncDirectory(const char *directory)
{
    const int parent = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0)
        return errno;
    const int error = fsync(parent) < 0 ? errno : 0;
    close(parent);
    return error;
}

int ReadAt(int file, void *data, std::size_t size, off_t offset)
{
    auto *bytes = static_cast<unsigned char *>(data);
    while (size != 0) {
        const auto read = pread(file, bytes, size, offset);
        if (read < 0 && errno == EINTR)
            continue;
        if (read <= 0)
            return read < 0 ? errno : EIO;
        bytes += read;
        size -= static_cast<std::size_t>(read);
        offset += read;
    }
    return 0;
}

int WriteAt(int file, const unsigned char *data, std::size_t size, off_t offset)
{
    while (size != 0) {
        const auto wrote = pwrite(file, data, size, offset);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            return wrote < 0 ? errno : EIO;
        data += wrote;
        size -= static_cast<std::size_t>(wrote);
        offset += wrote;
    }
    return 0;
}

class GzipInput {
public:
    GzipInput(int fd, std::uint64_t offset, std::uint64_t length)
        : fd_(fd), offset_(offset), length_(length) {}

    ~GzipInput()
    {
        if (initialized_)
            inflateEnd(&stream_);
    }

    int Init()
    {
        const int status = inflateInit2(&stream_, MAX_WBITS + 16);
        initialized_ = status == Z_OK;
        return initialized_ ? 0 : status == Z_MEM_ERROR ? ENOMEM : EIO;
    }

    int ReadExact(unsigned char *data, std::size_t size)
    {
        std::size_t produced = 0;
        const int error = Read(data, size, produced);
        return error ? error : produced == size ? 0 : EBADMSG;
    }

    // Reads up to `size` bytes; `produced` is short only when the stream ends.
    int ReadSome(unsigned char *data, std::size_t size, std::size_t &produced)
    {
        return Read(data, size, produced);
    }

    bool Ended() const
    {
        return ended_;
    }

    int Finish()
    {
        unsigned char extra{};
        std::size_t produced = 0;
        const int error = Read(&extra, 1, produced);
        if (error)
            return error;
        return ended_ && !produced && !stream_.avail_in && read_ == length_ ? 0 : EBADMSG;
    }

private:
    int Read(unsigned char *data, std::size_t size, std::size_t &produced)
    {
        stream_.next_out = data;
        stream_.avail_out = size;
        while (stream_.avail_out && !ended_) {
            if (!stream_.avail_in && read_ < length_) {
                const auto count = pread(fd_, compressed_.data(),
                    std::min<std::uint64_t>(compressed_.size(), length_ - read_), offset_ + read_);
                if (count < 0 && errno == EINTR)
                    continue;
                if (count <= 0)
                    return count < 0 ? errno : EIO;
                read_ += count;
                stream_.next_in = compressed_.data();
                stream_.avail_in = count;
            }
            const int status = inflate(&stream_, Z_NO_FLUSH);
            if (status != Z_OK && status != Z_STREAM_END)
                return status == Z_MEM_ERROR ? ENOMEM : EBADMSG;
            ended_ = status == Z_STREAM_END;
        }
        produced = size - stream_.avail_out;
        return 0;
    }

    int fd_;
    std::uint64_t offset_, length_;
    std::uint64_t read_ = 0;
    std::array<unsigned char, 65536> compressed_;
    z_stream stream_{};
    bool initialized_ = false;
    bool ended_ = false;
};

std::uint32_t ReadLe(const unsigned char *bytes, std::size_t size)
{
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < size; ++i)
        value |= std::uint32_t{bytes[i]} << (8 * i);
    return value;
}

std::uint64_t ReadLe64(const unsigned char *bytes)
{
    return ReadLe(bytes, 4) | (std::uint64_t{ReadLe(bytes + 4, 4)} << 32);
}

void WriteLe(unsigned char *bytes, std::uint64_t value, std::size_t size)
{
    for (std::size_t i = 0; i < size; ++i)
        bytes[i] = value >> (8 * i);
}

// The desktop disk's GPT: one Linux filesystem partition that starts at sector
// 2048. DiskImage uses these fixed offsets for the images it can grow; a
// different layout is left untouched.
constexpr std::uint64_t GptTableSectors = 32;

struct Gpt {
    std::array<unsigned char, SectorSize> header;
    std::array<unsigned char, GptTableSectors * SectorSize> table;
};

bool ReadGpt(int file, Gpt &gpt, std::uint64_t last, bool primary, bool singleLinuxPartition = true)
{
    auto *header = gpt.header.data();
    const auto where = primary ? 1 : last;
    const auto table = primary ? 2 : last - GptTableSectors;
    if (ReadAt(file, header, gpt.header.size(), where * SectorSize) != 0 ||
        std::memcmp(header, "EFI PART", 8) != 0 ||
        ReadLe(header + 8, 4) != 0x10000 || ReadLe(header + 12, 4) != GptHeaderSize ||
        ReadLe64(header + 24) != where || ReadLe64(header + 32) != (primary ? last : 1) ||
        ReadLe64(header + 40) > 2048 || ReadLe64(header + 48) != last - GptTableSectors - 1 ||
        ReadLe64(header + 72) != table || ReadLe(header + 80, 4) != 128 ||
        ReadLe(header + 84, 4) != 128)
        return false;

    const auto checksum = ReadLe(header + 16, 4);
    WriteLe(header + 16, 0, 4);
    if (crc32(0, header, GptHeaderSize) != checksum ||
        ReadAt(file, gpt.table.data(), gpt.table.size(), table * SectorSize) != 0 ||
        crc32(0, gpt.table.data(), gpt.table.size()) != ReadLe(header + 88, 4))
        return false;
    if (!singleLinuxPartition)
        return true;

    constexpr unsigned char linuxFilesystem[] = {
        0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47, 0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4};
    const auto end = ReadLe64(gpt.table.data() + 40);
    return std::memcmp(gpt.table.data(), linuxFilesystem, sizeof(linuxFilesystem)) == 0 &&
        ReadLe64(gpt.table.data() + 32) == 2048 &&
        end >= 2048 && end <= last - GptTableSectors - 1 &&
        std::all_of(gpt.table.begin() + 128, gpt.table.end(), [](auto byte) { return byte == 0; });
}

int WriteGpt(int file, Gpt &gpt, std::uint64_t last, bool primary)
{
    auto *header = gpt.header.data();
    const auto where = primary ? 1 : last;
    const auto table = primary ? 2 : last - GptTableSectors;
    WriteLe(header + 24, where, 8);
    WriteLe(header + 32, primary ? last : 1, 8);
    WriteLe(header + 48, last - GptTableSectors - 1, 8);
    WriteLe(header + 72, table, 8);
    WriteLe(header + 88, crc32(0, gpt.table.data(), gpt.table.size()), 4);
    WriteLe(header + 16, 0, 4);
    WriteLe(header + 16, crc32(0, header, GptHeaderSize), 4);
    if (const int error = WriteAt(file, gpt.table.data(), gpt.table.size(), table * SectorSize))
        return error;
    return WriteAt(file, header, gpt.header.size(), where * SectorSize);
}

int CheckFilesystem(int file, const Gpt &gpt, bool &grow)
{
    std::array<unsigned char, 340> superblock;
    const auto partition = ReadLe64(gpt.table.data() + 32);
    if (ReadAt(file, superblock.data(), superblock.size(), partition * SectorSize + 1024) != 0 ||
        ReadLe(superblock.data() + 56, 2) != 0xef53)
        return EINVAL;
    const auto blockShift = ReadLe(superblock.data() + 24, 4);
    if (blockShift > 6)
        return EINVAL;
    auto blocks = std::uint64_t{ReadLe(superblock.data() + 4, 4)};
    if (ReadLe(superblock.data() + 96, 4) & 0x80)
        blocks |= std::uint64_t{ReadLe(superblock.data() + 336, 4)} << 32;
    const auto partitionBytes = (ReadLe64(gpt.table.data() + 40) - partition + 1) * SectorSize;
    const auto availableBlocks = partitionBytes / (1024ULL << blockShift);
    if (!blocks || blocks > availableBlocks)
        return EINVAL;
    grow = blocks < availableBlocks;
    return 0;
}

int GrowGptDisk(int file, std::uint64_t existing, std::uint64_t legacy, std::uint64_t target,
    bool &grow)
{
    const auto oldLast = legacy / SectorSize - 1;
    const auto last = target / SectorSize - 1;
    Gpt gpt;
    if (existing == target && ReadGpt(file, gpt, last, true))
        return CheckFilesystem(file, gpt, grow);
    if (!(existing == target && ReadGpt(file, gpt, last, false)) &&
        !ReadGpt(file, gpt, oldLast, true) && !ReadGpt(file, gpt, oldLast, false))
        return EINVAL;

    if (const int error = CheckFilesystem(file, gpt, grow))
        return error;
    std::array<unsigned char, SectorSize> mbr;
    if (ReadAt(file, mbr.data(), mbr.size(), 0) != 0 ||
        mbr[450] != 0xee || ReadLe(mbr.data() + 454, 4) != 1 || ReadLe(mbr.data() + 510, 2) != 0xaa55)
        return EINVAL;
    if (existing != target && ftruncate(file, target) < 0)
        return errno;
    WriteLe(gpt.table.data() + 40, last - GptTableSectors - 1, 8);

    // Commit a valid backup first. A restart can reconstruct the primary
    // from it even if writing the primary table or header was interrupted.
    if (const int error = WriteGpt(file, gpt, last, false))
        return error;
    if (fsync(file) < 0)
        return errno;
    unsigned char mbrSize[4];
    WriteLe(mbrSize, std::min<std::uint64_t>(last, UINT32_MAX), sizeof(mbrSize));
    if (const int error = WriteAt(file, mbrSize, sizeof(mbrSize), 458))
        return error;
    if (const int error = WriteGpt(file, gpt, last, true))
        return error;
    if (fsync(file) < 0)
        return errno;
    return CheckFilesystem(file, gpt, grow);
}

int CopyData(GzipInput &seed, int target, std::uint64_t offset, std::uint64_t size)
{
    std::array<unsigned char, 65536> data;
    while (size) {
        const auto count = std::min<std::uint64_t>(data.size(), size);
        if (const int error = seed.ReadExact(data.data(), count))
            return error;
        if (std::any_of(data.begin(), data.begin() + count, [](auto value) { return value != 0; })) {
            if (const int error = WriteAt(target, data.data(), count, offset))
                return error;
        }
        size -= count;
        offset += count;
    }
    return 0;
}

// Android sparse image version 1, RAW and DONT_CARE chunks. The outer gzip
// stream verifies the transmitted data, so the image checksum is unused.
// Format: AOSP platform/system/core libsparse/sparse_format.h
constexpr std::uint32_t SparseMagic = 0xed26ff3a;

int UnpackSparse(GzipInput &seed, int target, std::uint64_t size)
{
    std::array<unsigned char, 24> header;
    if (const int error = seed.ReadExact(header.data(), header.size()))
        return error;
    const auto blockSize = ReadLe(header.data() + 8, 4);
    const auto blocks = ReadLe(header.data() + 12, 4);
    const auto chunks = ReadLe(header.data() + 16, 4);
    if (ReadLe(header.data(), 2) != 1 || ReadLe(header.data() + 2, 2) != 0 ||
        ReadLe(header.data() + 4, 2) != 28 || ReadLe(header.data() + 6, 2) != 12 ||
        blockSize != 4096 || std::uint64_t{blockSize} * blocks != size ||
        !chunks || chunks > blocks || ReadLe(header.data() + 20, 4) != 0)
        return EBADMSG;

    std::uint64_t offset = 0;
    for (std::uint32_t i = 0; i < chunks; ++i) {
        std::array<unsigned char, 12> chunk;
        if (const int error = seed.ReadExact(chunk.data(), chunk.size()))
            return error;
        const auto type = ReadLe(chunk.data(), 2);
        const auto bytes = std::uint64_t{ReadLe(chunk.data() + 4, 4)} * blockSize;
        const auto encodedSize = ReadLe(chunk.data() + 8, 4);
        if (!bytes || bytes > size - offset)
            return EBADMSG;
        if (type == 0xcac1 && encodedSize == chunk.size() + bytes) {
            if (const int error = CopyData(seed, target, offset, bytes))
                return error;
        } else if (type != 0xcac3 || encodedSize != chunk.size()) {
            return EBADMSG;
        }
        offset += bytes;
    }
    return offset == size ? 0 : EBADMSG;
}

std::uint32_t Get32(const unsigned char *data)
{
    return static_cast<std::uint32_t>(data[0]) | static_cast<std::uint32_t>(data[1]) << 8 |
        static_cast<std::uint32_t>(data[2]) << 16 | static_cast<std::uint32_t>(data[3]) << 24;
}

std::uint64_t Get64(const unsigned char *data)
{
    return static_cast<std::uint64_t>(Get32(data)) | static_cast<std::uint64_t>(Get32(data + 4)) << 32;
}

void Put32(unsigned char *data, std::uint32_t value)
{
    data[0] = static_cast<unsigned char>(value);
    data[1] = static_cast<unsigned char>(value >> 8);
    data[2] = static_cast<unsigned char>(value >> 16);
    data[3] = static_cast<unsigned char>(value >> 24);
}

void Put64(unsigned char *data, std::uint64_t value)
{
    Put32(data, static_cast<std::uint32_t>(value));
    Put32(data + 4, static_cast<std::uint32_t>(value >> 32));
}

std::uint32_t Crc32(const unsigned char *data, std::size_t size)
{
    return static_cast<std::uint32_t>(crc32(0, data, static_cast<uInt>(size)));
}

// What the primary header says the disk's capacity is, in bytes, and the
// userdata entry it must carry at that capacity.
struct GptState {
    std::uint64_t bytes{0};
    std::uint64_t lastUsable{0};
    std::uint64_t entryLba{0};
    std::uint32_t entryCount{0};
    std::uint32_t entrySize{0};
    std::vector<unsigned char> entries;
    std::size_t userdata{0};
};

int ReadGptState(int file, GptState &state)
{
    std::array<unsigned char, SectorSize> header{};
    if (const int error = ReadAt(file, header.data(), header.size(), SectorSize))
        return error;
    if (std::memcmp(header.data(), "EFI PART", 8) != 0)
        return EINVAL;
    const std::uint32_t headerSize = Get32(header.data() + 12);
    if (headerSize < GptHeaderSize || headerSize > SectorSize)
        return EINVAL;
    const std::uint64_t lastUsable = Get64(header.data() + 48);
    if (lastUsable < UserdataStartSector + 1)
        return EINVAL;
    state.bytes = (lastUsable + 34) * SectorSize;
    state.lastUsable = lastUsable;
    state.entryLba = Get64(header.data() + 72);
    state.entryCount = Get32(header.data() + 80);
    state.entrySize = Get32(header.data() + 84);
    if (state.entrySize < 128 || state.entryCount == 0 || state.entryCount > 4096 ||
        state.entryLba < 2 || state.entryLba >= lastUsable)
        return EINVAL;
    const std::uint64_t entriesSize =
        static_cast<std::uint64_t>(state.entryCount) * state.entrySize;
    if (entriesSize > 1ULL << 20)
        return EINVAL;
    state.entries.resize(static_cast<std::size_t>(entriesSize));
    if (const int error = ReadAt(file, state.entries.data(), state.entries.size(),
            static_cast<off_t>(state.entryLba * SectorSize)))
        return error;
    // The GPT name is UTF-16LE; "userdata" keeps its ASCII bytes alternating
    // with zeroes.
    static const unsigned char name[16] =
        {'u', 0, 's', 0, 'e', 0, 'r', 0, 'd', 0, 'a', 0, 't', 0, 'a', 0};
    state.userdata = state.entries.size();
    for (std::uint32_t index = 0; index < state.entryCount; ++index) {
        const unsigned char *entry =
            state.entries.data() + static_cast<std::size_t>(index) * state.entrySize;
        if (std::memcmp(entry + GptEntryNameOffset, name, sizeof(name)) != 0)
            continue;
        if (state.userdata != state.entries.size())
            return EINVAL;
        state.userdata = static_cast<std::size_t>(index) * state.entrySize;
    }
    return state.userdata == state.entries.size() ? EINVAL : 0;
}

// Whether the disk's partition table describes exactly `bytes` of storage: the
// primary header's last usable sector is the one that size implies, and the
// userdata partition starts where the layout puts it and ends at that sector.
int ValidateGpt(int file, std::uint64_t bytes)
{
    if (bytes % SectorSize != 0 || bytes < (68 * SectorSize))
        return EINVAL;
    GptState state;
    if (const int error = ReadGptState(file, state))
        return error;
    if (state.bytes != bytes)
        return EINVAL;
    const std::uint64_t sectors = bytes / SectorSize;
    if (sectors <= DataTrailingFreeSectors + UserdataStartSector)
        return EINVAL;
    // The userdata partition fills the disk up to the trailing free space.
    const unsigned char *entry = state.entries.data() + state.userdata;
    if (Get64(entry + 32) != UserdataStartSector ||
        Get64(entry + 40) != sectors - 1 - DataTrailingFreeSectors)
        return EINVAL;
    return 0;
}

// Raises the capacity of a valid disk from `oldBytes` to `newBytes`. The
// userdata partition fills the grown disk; the primary header is written last,
// so an interrupted grow leaves the old table in force and the next prepare
// finishes it from the header's own capacity.
int GrowGpt(int file, std::uint64_t oldBytes, std::uint64_t newBytes)
{
    if (oldBytes % SectorSize != 0 || newBytes % SectorSize != 0 || newBytes <= oldBytes)
        return EINVAL;
    GptState state;
    if (const int error = ReadGptState(file, state))
        return error;
    if (state.bytes != oldBytes)
        return EINVAL;
    const std::uint64_t oldSectors = oldBytes / SectorSize;
    const std::uint64_t newSectors = newBytes / SectorSize;
    if (newSectors <= oldSectors || oldSectors <= DataTrailingFreeSectors + UserdataStartSector)
        return EINVAL;
    const std::uint64_t oldEnd = oldSectors - 1 - DataTrailingFreeSectors;
    const std::uint64_t newEnd = newSectors - 1 - DataTrailingFreeSectors;
    const std::uint64_t newLastUsable = newSectors - 34;
    unsigned char *entry = state.entries.data() + state.userdata;
    const std::uint64_t start = Get64(entry + 32);
    const std::uint64_t end = Get64(entry + 40);
    // A grow that wrote the backup copy but not the primary table leaves the
    // entry already at the new end; both are accepted.
    if (start != UserdataStartSector || (end != oldEnd && end != newEnd))
        return EINVAL;
    Put64(entry + 40, newEnd);
    const std::uint32_t entriesCrc = Crc32(state.entries.data(), state.entries.size());

    if (ftruncate(file, static_cast<off_t>(newBytes)) < 0)
        return errno;

    // The protective MBR states the disk's last sector in its one entry.
    std::array<unsigned char, SectorSize> mbr{};
    if (const int error = ReadAt(file, mbr.data(), mbr.size(), 0))
        return error;
    if (mbr[450] != 0xEE)
        return EINVAL;
    Put32(mbr.data() + 458, static_cast<std::uint32_t>(
        std::min<std::uint64_t>(newSectors - 1, 0xFFFFFFFF)));
    if (const int error = WriteAt(file, mbr.data(), mbr.size(), 0))
        return error;

    std::array<unsigned char, SectorSize> header{};
    if (const int error = ReadAt(file, header.data(), header.size(), SectorSize))
        return error;
    const std::uint32_t headerSize = Get32(header.data() + 12);
    // The backup table first, so the commit below points at a complete one.
    const std::uint64_t backupEntryLba = newSectors - 33;
    if (const int error = WriteAt(file, state.entries.data(), state.entries.size(),
            static_cast<off_t>(backupEntryLba * SectorSize)))
        return error;
    Put64(header.data() + 24, newSectors - 1);
    Put64(header.data() + 32, 1);
    Put64(header.data() + 48, newLastUsable);
    Put64(header.data() + 72, backupEntryLba);
    Put32(header.data() + 88, entriesCrc);
    Put32(header.data() + 16, 0);
    Put32(header.data() + 16, Crc32(header.data(), headerSize));
    if (const int error = WriteAt(file, header.data(), header.size(),
            static_cast<off_t>((newSectors - 1) * SectorSize)))
        return error;

    // The primary copy: the updated partition array, then its header.
    if (const int error = WriteAt(file, state.entries.data(), state.entries.size(),
            static_cast<off_t>(state.entryLba * SectorSize)))
        return error;
    std::array<unsigned char, SectorSize> primary{};
    if (const int error = ReadAt(file, primary.data(), primary.size(), SectorSize))
        return error;
    Put64(primary.data() + 24, 1);
    Put64(primary.data() + 32, newSectors - 1);
    Put64(primary.data() + 48, newLastUsable);
    Put64(primary.data() + 72, state.entryLba);
    Put32(primary.data() + 88, entriesCrc);
    Put32(primary.data() + 16, 0);
    Put32(primary.data() + 16, Crc32(primary.data(), headerSize));
    if (const int error = WriteAt(file, primary.data(), primary.size(), SectorSize))
        return error;
    return fsync(file) < 0 ? errno : 0;
}

// Brings an existing disk to `requested` bytes. A disk is never shrunk; a
// larger one is checked against its own size, and a request below it succeeds
// as it is.
int PrepareExisting(int file, std::uint64_t existing, std::uint64_t requested)
{
    if (existing % SectorSize != 0 || requested % SectorSize != 0)
        return EINVAL;
    if (existing > requested)
        return ValidateGpt(file, existing);
    if (existing == requested) {
        // A fixed-size Linux disk already has its partition table at the
        // requested capacity and does not use the growable userdata layout.
        Gpt primary, backup;
        const auto sectors = existing / SectorSize;
        if (sectors > 2048 + GptTableSectors + 1 &&
            ReadGpt(file, primary, sectors - 1, true, false) &&
            ReadGpt(file, backup, sectors - 1, false, false) && primary.table == backup.table)
            return 0;
        if (const int error = ValidateGpt(file, existing); error != EINVAL)
            return error;
        // A grow that did not commit its primary header leaves the disk at
        // its old capacity in that header; finish it.
        GptState state;
        if (const int error = ReadGptState(file, state))
            return error;
        if (state.bytes >= existing)
            return EINVAL;
        return GrowGpt(file, state.bytes, existing);
    }
    if (const int error = ValidateGpt(file, existing))
        return error;
    return GrowGpt(file, existing, requested);
}

// Unpacks the seed into `target` at `size`. A seed that starts with the sparse
// magic describes the whole disk; otherwise the stream carries the raw disk
// bytes and may be shorter, which `stored` reports so the caller can grow the
// data disk's partition table over the sparse tail.
int Unpack(int seed, std::uint64_t offset, std::uint64_t length, int target, std::uint64_t size,
    std::uint64_t &stored)
{
    struct stat source{};
    if (fstat(seed, &source) < 0)
        return errno;
    if (!S_ISREG(source.st_mode) || source.st_size < 0 || offset > static_cast<std::uint64_t>(source.st_size) ||
        length == 0 || length > static_cast<std::uint64_t>(source.st_size) - offset)
        return EINVAL;
    if (size < 4)
        return EINVAL;
    if (ftruncate(target, static_cast<off_t>(size)) < 0)
        return errno;
    GzipInput input(seed, offset, length);
    if (const int error = input.Init())
        return error;
    std::array<unsigned char, 4> prefix;
    if (const int error = input.ReadExact(prefix.data(), prefix.size()))
        return error;
    if (ReadLe(prefix.data(), prefix.size()) == SparseMagic) {
        if (const int error = UnpackSparse(input, target, size))
            return error;
        stored = size;
        return input.Finish();
    }
    // The raw stream always consumed these bytes, even when the first
    // block is zero and can remain a sparse hole.
    stored = prefix.size();
    if (ReadLe(prefix.data(), prefix.size()) != 0) {
        if (const int error = WriteAt(target, prefix.data(), prefix.size(), 0))
            return error;
    }
    std::array<unsigned char, 65536> data;
    while (true) {
        std::size_t produced = 0;
        if (const int error = input.ReadSome(data.data(), data.size(), produced))
            return error;
        if (produced != 0) {
            if (produced > size - stored)
                return EBADMSG;
            if (std::any_of(data.begin(), data.begin() + produced, [](auto value) { return value != 0; })) {
                if (const int error = WriteAt(target, data.data(), produced, static_cast<off_t>(stored)))
                    return error;
            }
            stored += produced;
        }
        if (input.Ended())
            break;
        if (produced == 0)
            return EBADMSG;
    }
    return input.Finish();
}

} // namespace

DiskImage::~DiskImage()
{
    if (lockFd_ >= 0)
        close(lockFd_);
}

int DiskImage::Lock(const char *directory, const char *name)
{
    path = std::string(directory) + '/' + name;
    const auto lockPath = path + ".lock";
    lockFd_ = open(lockPath.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (lockFd_ < 0)
        return errno;
    flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    if (fcntl(lockFd_, F_OFD_SETLK, &lock) < 0)
        return errno;
    return 0;
}

int DiskImage::UseExisting(const char *directory, const char *name, std::uint64_t minimum, std::uint64_t maximum)
{
    if (const int locked = Lock(directory, name))
        return locked;
    struct stat existing{};
    if (lstat(path.c_str(), &existing) != 0)
        return errno;
    const auto size = static_cast<std::uint64_t>(existing.st_size);
    return S_ISREG(existing.st_mode) && size >= minimum && size <= maximum && size % 512 == 0 ? 0 : EINVAL;
}

int DiskImage::Prepare(const char *directory, const char *name, int seed, std::uint64_t offset,
    std::uint64_t length, std::uint64_t size, std::uint64_t legacySize)
{
    if (const int locked = Lock(directory, name))
        return locked;
    const auto temporary = path + ".new";
    struct stat existing{};
    if (lstat(path.c_str(), &existing) == 0) {
        const auto existingSize = static_cast<std::uint64_t>(existing.st_size);
        if (!S_ISREG(existing.st_mode))
            return EINVAL;
        if (!legacySize) {
            // The Android data disk: its userdata partition fills the disk,
            // and the requested capacity rewrites the table over the tail.
            const int file = open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
            if (file < 0)
                return errno;
            int error = PrepareExisting(file, existingSize, size);
            if (!error && fsync(file) < 0)
                error = errno;
            if (close(file) < 0 && !error)
                error = errno;
            return error;
        }
        if ((existingSize != size && existingSize != legacySize) ||
            legacySize < 2 * 1048576 || legacySize >= size ||
            legacySize % SectorSize || size % SectorSize)
            return EINVAL;
        const int file = open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (file < 0)
            return errno;
        const int error = GrowGptDisk(file, existingSize, legacySize, size, needsFilesystemGrow_);
        close(file);
        return error;
    }
    if (errno != ENOENT)
        return errno;
    if (unlink(temporary.c_str()) < 0 && errno != ENOENT)
        return errno;
    const int file = open(temporary.c_str(), O_EXCL | O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (file < 0)
        return errno;
    std::uint64_t stored = 0;
    int error = Unpack(seed, offset, length, file, size, stored);
    if (!error && legacySize) {
        if (stored != size) {
            error = EBADMSG;
        } else {
            Gpt gpt;
            error = ReadGpt(file, gpt, size / SectorSize - 1, true)
                ? CheckFilesystem(file, gpt, needsFilesystemGrow_) : EBADMSG;
        }
    } else if (!error && stored < size) {
        error = GrowGpt(file, stored, size);
    }
    if (!error && fsync(file) < 0)
        error = errno;
    if (close(file) < 0 && !error)
        error = errno;
    if (!error && rename(temporary.c_str(), path.c_str()) < 0)
        error = errno;
    if (error) {
        unlink(temporary.c_str());
        return error;
    }
    return SyncDirectory(directory);
}

int DiskImage::Reset(const char *directory, const char *name)
{
    if (const int locked = Lock(directory, name))
        return locked;
    // A failed seed must not prevent retrying reset. Keep the lock inode
    // intact so concurrent sessions always lock the same file.
    const auto temporary = path + ".new";
    if (unlink(temporary.c_str()) < 0 && errno != ENOENT)
        return errno;
    if (unlink(path.c_str()) < 0 && errno != ENOENT)
        return errno;
    return SyncDirectory(directory);
}
