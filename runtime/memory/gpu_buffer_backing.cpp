// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpu_buffer_backing.hpp"

#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>

namespace uml::ohos {
namespace {

using uml::platform::UniqueDescriptor;

struct Mapping {
    int fd;
    std::size_t length;
};

std::mutex registryMutex;
std::map<std::pair<dev_t, ino_t>, Mapping> registry;

UniqueDescriptor makeHandle(const char *cacheDir)
{
    std::string path = std::string(cacheDir) + "/uml-gpu.XXXXXX";
    const UniqueDescriptor file(mkostemp(path.data(), O_CLOEXEC));
    if (file.get() < 0)
        return {};

    // vhost and UML inspect the length with fstat. A stale handle must
    // fail mmap after deregistration even if a peer kept a duplicate.
    UniqueDescriptor handle(open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW));
    if (unlink(path.c_str()) != 0 || handle.get() < 0)
        return {};

    struct stat original {}, reopened {};
    if (fstat(file.get(), &original) < 0 || fstat(handle.get(), &reopened) < 0 ||
        original.st_dev != reopened.st_dev || original.st_ino != reopened.st_ino) {
        errno = EIO;
        return {};
    }
    return handle;
}

} // namespace

GpuBufferBacking::GpuBufferBacking(UniqueDescriptor token, UniqueDescriptor backing,
    Identity identity, std::size_t length) noexcept
    : token_(std::move(token)), backing_(std::move(backing)), identity_(identity), length_(length)
{
}

std::unique_ptr<GpuBufferBacking> GpuBufferBacking::import(const char *cacheDir, int backingFd,
    std::size_t length)
{
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (!cacheDir || !*cacheDir || pageSize <= 0 || !length || length % pageSize ||
        length > static_cast<std::uintmax_t>(std::numeric_limits<off_t>::max())) {
        errno = EINVAL;
        return {};
    }
    UniqueDescriptor backing(fcntl(backingFd, F_DUPFD_CLOEXEC, 0));
    if (backing.get() < 0)
        return {};

    // A CPU-visible allocation must support a writable shared view for the
    // complete exported range. Keep this distinct from the handle's length.
    struct stat allocation {};
    if (fstat(backing.get(), &allocation) < 0)
        return {};
    if (S_ISREG(allocation.st_mode) &&
        (allocation.st_size < 0 || length > static_cast<std::uintmax_t>(allocation.st_size))) {
        errno = EINVAL;
        return {};
    }
    void *view = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, backing.get(), 0);
    if (view == MAP_FAILED || munmap(view, length) < 0)
        return {};

    auto token = makeHandle(cacheDir);
    struct stat status {};
    if (token.get() < 0 || ftruncate(token.get(), static_cast<off_t>(length)) < 0 ||
        fstat(token.get(), &status) < 0)
        return {};

    const Identity identity{status.st_dev, status.st_ino};
    auto owner = std::unique_ptr<GpuBufferBacking>(
        new GpuBufferBacking(std::move(token), std::move(backing), identity, length));
    {
        std::lock_guard guard(registryMutex);
        registry.emplace(identity, Mapping{owner->backing_.get(), length});
    }
    return owner;
}

GpuBufferBacking::~GpuBufferBacking()
{
    std::lock_guard guard(registryMutex);
    registry.erase(identity_);
}

UniqueDescriptor GpuBufferBacking::exportHandle() const noexcept
{
    return UniqueDescriptor(fcntl(token_.get(), F_DUPFD_CLOEXEC, 0));
}

bool mapGpuBufferBacking(int fd, void *address, std::size_t length, int protection,
    off_t offset, void **result) noexcept
{
    struct stat info {};
    if (fstat(fd, &info) < 0)
        return false;

    std::lock_guard guard(registryMutex);
    const auto entry = registry.find({info.st_dev, info.st_ino});
    if (entry == registry.end())
        return false;
    const auto &backing = entry->second;
    if (offset < 0 || static_cast<std::uintmax_t>(offset) > backing.length || !length ||
        length > backing.length - static_cast<std::size_t>(offset) ||
        (protection & ~(PROT_READ | PROT_WRITE))) {
        errno = EINVAL;
        *result = MAP_FAILED;
        return true;
    }
    *result = mmap(address, length, protection, MAP_SHARED | (address ? MAP_FIXED : 0), backing.fd, offset);
    return true;
}

} // namespace uml::ohos
