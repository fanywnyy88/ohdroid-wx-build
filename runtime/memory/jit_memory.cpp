// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The OHOS owner of executable memory. WineTong's FEXCore worker has used
 * this mapping since before the AArch64 JIT port: anonymous RWX pages for
 * generated code, an RW data area between guard pages, and instruction-cache
 * publication through the compiler's AArch64 sequence.
 *
 * The API and its semantics come from the pinned Kernarium checkout
 * (darwin/cpu/jit_memory/executable_memory.hpp). Upstream's macOS route uses
 * MAP_JIT and a per-thread write window, and its iOS route writes through a
 * second mapping. OHOS grants RWX anonymous mappings to a process whose
 * profile carries ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY, so the
 * writable alias is the executable address itself and set_writable() has
 * nothing to open or close.
 */
#include "cpu/jit_memory/executable_memory.hpp"

#include <cstddef>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

namespace uml::cpu::jit_memory {
namespace {

std::size_t host_page_size() noexcept
{
    static const auto page = static_cast<std::size_t>(getpagesize());
    return page;
}

} // namespace

bool available() noexcept
{
#if defined(UML_OHOS_JIT_MEMORY_DENY)
    // Verification builds only: exercise the session's gadget fallback.
    return false;
#endif
    // The profile fixes the permission for the life of the process, so probe
    // once. The JIT engine calls this on every guest entry.
    static const bool available = [] {
        const auto size = host_page_size();
        auto *mapping = allocate(size);
        if (mapping == nullptr)
            return false;
        release(mapping, size);
        return true;
    }();
    return available;
}

void *allocate(std::size_t size) noexcept
{
    if (size == 0)
        return nullptr;
    // This worker is built for a Profile with ALLOW_WRITABLE_CODE_MEMORY.
    void *mapping = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return mapping == MAP_FAILED ? nullptr : mapping;
}

void release(void *mapping, std::size_t size)
{
    if (mapping != nullptr && size != 0)
        munmap(mapping, size);
}

void set_writable(bool)
{
    // The OHOS mapping is RWX for its whole life. FEXCore and the AArch64
    // JIT publish code with invalidate_instruction_cache() below.
}

void *writable_alias(void *executable) noexcept
{
    return executable;
}

void retire_written_pages(void *, std::size_t)
{
    // OHOS uses one mapping for writes and execution. There is no alias
    // page table to release while the executable pages remain live.
}

void invalidate_instruction_cache(void *code, std::size_t size)
{
    if (code == nullptr || size == 0)
        return;
    auto *begin = static_cast<char *>(code);
    __builtin___clear_cache(begin, begin + size);
}

void *reserve_guarded(std::size_t size) noexcept
{
    const auto page = host_page_size();
    if (size == 0 || size % page != 0 ||
        size > std::numeric_limits<std::size_t>::max() - 2 * page)
        return nullptr;
    const auto total = size + 2 * page;
    void *base = mmap(nullptr, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS,
        -1, 0);
    if (base == MAP_FAILED)
        return nullptr;
    auto *data = static_cast<char *>(base) + page;
    if (mprotect(data, size, PROT_READ | PROT_WRITE) != 0) {
        munmap(base, total);
        return nullptr;
    }
    return data;
}

void release_guarded(void *data, std::size_t size)
{
    if (data == nullptr || size == 0)
        return;
    const auto page = host_page_size();
    munmap(static_cast<char *>(data) - page, size + 2 * page);
}

bool debugger_route() noexcept
{
    return false;
}

bool debugger_attached() noexcept
{
    return false;
}

RegionStatus prepare_debugger_region(std::size_t) noexcept
{
    return RegionStatus::unsupported;
}

void release_debugger() noexcept
{
}

std::size_t prepared_region_bytes() noexcept
{
    return 0;
}

} // namespace uml::cpu::jit_memory
