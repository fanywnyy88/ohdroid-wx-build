// SPDX-License-Identifier: GPL-2.0-or-later
#include "memory/gpu_buffer_backing.hpp"
#include "memory/shared_backing.hpp"

#include <cassert>
#include <cstdio>
#include <sys/mman.h>

using uml::memory::acquire_shared_backing_view;
using uml::ohos::GpuBufferBacking;
using uml::ohos::mapGpuBufferBacking;
using uml::platform::UniqueDescriptor;

int main(int argc, char **argv)
{
    assert(argc == 2);
    const long page = sysconf(_SC_PAGESIZE);
    assert(page > 0);
    const auto length = static_cast<std::size_t>(page) * 2;
    UniqueDescriptor first(memfd_create("first", MFD_CLOEXEC));
    UniqueDescriptor second(memfd_create("second", MFD_CLOEXEC));
    assert(ftruncate(first.get(), length) == 0 && ftruncate(second.get(), length) == 0);
    assert(!GpuBufferBacking::import(argv[1], first.get(), length + page));
    auto firstBacking = GpuBufferBacking::import(argv[1], first.get(), length);
    auto secondBacking = GpuBufferBacking::import(argv[1], second.get(), length);
    assert(firstBacking && secondBacking && firstBacking->size() == length);
    auto firstHandle = firstBacking->exportHandle();
    auto secondHandle = secondBacking->exportHandle();

    auto fileView = acquire_shared_backing_view(first.get(), page, page, PROT_READ);
    auto firstView = acquire_shared_backing_view(firstHandle.get(), page, page, PROT_READ | PROT_WRITE);
    auto secondView = acquire_shared_backing_view(secondHandle.get(), page, page, PROT_READ | PROT_WRITE);
    assert(fileView && firstView && secondView);
    first.reset();
    *static_cast<int *>(firstView.data()) = 123;
    assert(*static_cast<const int *>(fileView.data()) == 123);
    assert(*static_cast<const int *>(secondView.data()) == 0);
    assert(!acquire_shared_backing_view(firstHandle.get(), page, length, PROT_READ));
    assert(!acquire_shared_backing_view(firstHandle.get(), 0, page, PROT_EXEC));

    void *fixed = mmap(nullptr, page, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(fixed != MAP_FAILED);
    void *mapped = nullptr;
    assert(mapGpuBufferBacking(secondHandle.get(), fixed, page, PROT_READ, page, &mapped) &&
        mapped == fixed && *static_cast<const int *>(mapped) == 0);
    assert(munmap(mapped, page) == 0);

    firstView = {};
    firstBacking.reset();
    assert(!acquire_shared_backing_view(firstHandle.get(), page, page, PROT_READ));
    assert(errno == EACCES);
    assert(!acquire_shared_backing_view(firstHandle.get(), page, page, PROT_READ | PROT_WRITE));
    assert(errno == EACCES);
    assert(acquire_shared_backing_view(secondHandle.get(), page, page, PROT_READ));
    std::puts("GPU_SHARED_BACKING_HOST_CHECK=pass");
}
