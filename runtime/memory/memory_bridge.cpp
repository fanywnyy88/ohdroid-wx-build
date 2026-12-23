// SPDX-License-Identifier: GPL-2.0-or-later
#ifdef UML_OHOS_GPU_SHARED_BACKING
#include "gpu_buffer_backing.hpp"
#endif

#include "memory_bridge.h"
#include "ram_backing.h"

#include "memory/domain_contract.hpp"
#include "memory/mmu/address_layout.hpp"
#if DARWIN_UML_X86_64_GUEST
#include "memory/mmu/frame_accounting.hpp"
#endif
#include "uml/tlb_sync_ranges.h"
#include "uml_darwin_host.h"
#include "uml_darwin_memory.h"
#include "uml_darwin_static_mmu.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/mman.h>
#include <unistd.h>

extern "C" int uml_ohos_close_mapped_fd(int fd);

namespace {

using uml::memory::AddressDomain;
using uml::memory::ConfiguredAddressLayout;

constexpr size_t page_size = 4096;
constexpr char ram_token[] = "uml:anonymous-physical-memory";

struct KernelWindow {
    uintptr_t base{};
    size_t length{};
    size_t image_length{};
    int backing{-1};
    int kernel_backing{-1};
};

KernelWindow window;
uint64_t last_domain;
std::atomic_uint64_t admitted_domain;

bool current_domain(uint64_t &domain) noexcept
{
    domain = admitted_domain.load(std::memory_order_acquire);
    return domain != 0;
}

int invalid()
{
    errno = EINVAL;
    return -1;
}

int native_span(void *address, size_t length, bool allow_image)
{
    const auto start = reinterpret_cast<uintptr_t>(address);
    if (window.backing < 0 || start < window.base || !length ||
        start % page_size || length % page_size || length > window.length ||
        start - window.base > window.length - length)
        return invalid();
    if (!allow_image && start - window.base < window.image_length) {
        errno = EPERM;
        return -1;
    }
    return 0;
}

AddressDomain address_domain(const void *address, size_t length)
{
    return ConfiguredAddressLayout::classify(reinterpret_cast<uintptr_t>(address), length);
}

int native_map(void *address, int fd, unsigned long long offset, size_t length, int protection)
{
    if (native_span(address, length, false) < 0)
        return -1;
    if (offset > static_cast<unsigned long long>(std::numeric_limits<off_t>::max()) ||
        (protection & ~(PROT_READ | PROT_WRITE | PROT_EXEC)))
        return invalid();
    const auto slot = reinterpret_cast<uintptr_t>(address) - window.base;
    // Linux's kernel-range walker can request X for RAM aliases. All native
    // executable pages are installed from the signed ELF by the loader.
#ifdef UML_OHOS_GPU_SHARED_BACKING
    void *external = nullptr;
    if (uml::ohos::mapGpuBufferBacking(fd, address, length, protection & ~PROT_EXEC,
            static_cast<off_t>(offset), &external))
        return external == MAP_FAILED ? -1 : 0;
#endif
    if (uml_ohos_ram_map(reinterpret_cast<void *>(window.base), window.length, slot, length,
            fd, static_cast<off_t>(offset), protection & ~PROT_EXEC) == MAP_FAILED)
        return -1;
#if DARWIN_UML_X86_64_GUEST
    uml::memory::FrameAccounting::note_direct_map(address, length, fd, offset);
#endif
    return 0;
}

int native_unmap(void *address, size_t length)
{
    if (native_span(address, length, false) < 0)
        return -1;
    const auto slot = reinterpret_cast<uintptr_t>(address) - window.base;
    const int result = uml_ohos_ram_reset(reinterpret_cast<void *>(window.base), window.length, slot, length);
#if DARWIN_UML_X86_64_GUEST
    if (result == 0)
        uml::memory::FrameAccounting::note_direct_unmap(address, length);
#endif
    return result;
}

} // namespace

extern "C" int uml_ohos_memory_begin(void *base, size_t length, size_t image_length,
                                     const char *sandbox_directory)
{
    const auto start = reinterpret_cast<uintptr_t>(base);
    if (window.backing >= 0) {
        errno = EBUSY;
        return -1;
    }
    if (!start || !length || start % page_size || length % page_size ||
        image_length % page_size || image_length >= length ||
        length > UINTPTR_MAX - start)
        return invalid();
    if (sysconf(_SC_PAGESIZE) != page_size) {
        errno = ENOTSUP;
        return -1;
    }
    if (last_domain == UINT64_MAX) {
        errno = EOVERFLOW;
        return -1;
    }
    const int fd = uml_ohos_ram_open(sandbox_directory);
    if (fd < 0)
        return -1;
    if (!uml::memory::configure_native_address_window(start, start + length)) {
        close(fd);
        return invalid();
    }
    window = KernelWindow{start, length, image_length, fd};
    uml::memory::set_domain_provider(current_domain);
    admitted_domain.store(++last_domain, std::memory_order_release);
    return 0;
}

extern "C" void uml_ohos_memory_end(void)
{
    if (window.backing < 0)
        return;
#if DARWIN_UML_X86_64_GUEST
    uml::memory::FrameAccounting::note_direct_unmap(reinterpret_cast<void *>(window.base), window.length);
#endif
    uml::memory::retire_domain(admitted_domain.exchange(0, std::memory_order_acq_rel));
    if (window.kernel_backing >= 0)
        uml_ohos_close_mapped_fd(window.kernel_backing);
    uml_ohos_close_mapped_fd(window.backing);
    window = KernelWindow{};
    uml::memory::reset_native_address_window();
}

extern "C" int darwin_uml_open(const char *path, int flags, int mode)
{
    if (path && std::strcmp(path, ram_token) == 0) {
        if (window.backing < 0 || (flags & O_ACCMODE) != O_RDWR)
            return invalid();
        if (window.kernel_backing >= 0) {
            errno = EBUSY;
            return -1;
        }
        const int fd = fcntl(window.backing, F_DUPFD_CLOEXEC, 0);
        if (fd >= 0)
            window.kernel_backing = fd;
        return fd;
    }
    int fd;
    do {
        fd = open(path, flags, mode);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

extern "C" int darwin_uml_close(int fd)
{
    if (fd == window.kernel_backing)
        window.kernel_backing = -1;
    return uml_ohos_close_mapped_fd(fd);
}

extern "C" int darwin_uml_vm_map(void *address, int fd, unsigned long long offset,
    unsigned long length, int protection, int guest_code, int guest_writable)
{
    switch (address_domain(address, length)) {
    case AddressDomain::guest:
        return darwin_uml_static_vm_map(address, fd, offset, length, protection,
                                         guest_code, guest_writable);
    case AddressDomain::native:
        return native_map(address, fd, offset, length, protection);
    default:
        return invalid();
    }
}

extern "C" int darwin_uml_vm_map_generation(unsigned long generation, void *address,
    int fd, unsigned long long offset, unsigned long length, int protection,
    int guest_code, int guest_writable)
{
    if (address_domain(address, length) == AddressDomain::guest)
        return darwin_uml_static_vm_map_generation(generation, address, fd, offset, length,
                                                   protection, guest_code, guest_writable);
    return darwin_uml_vm_map(address, fd, offset, length, protection, guest_code, guest_writable);
}

extern "C" int darwin_uml_vm_protect(void *address, unsigned long length, int protection)
{
    if (address_domain(address, length) == AddressDomain::guest)
        return darwin_uml_static_vm_protect(address, length, protection);
    if (native_span(address, length, true) < 0)
        return -1;
    const auto slot = reinterpret_cast<uintptr_t>(address) - window.base;
    if ((protection & ~(PROT_READ | PROT_WRITE)) ||
        (slot < window.image_length && protection != PROT_READ)) {
        errno = EPERM;
        return -1;
    }
    return mprotect(address, length, protection);
}

extern "C" int darwin_uml_vm_unmap(void *address, unsigned long length)
{
    if (address_domain(address, length) == AddressDomain::guest)
        return darwin_uml_static_vm_unmap(address, length);
    return native_unmap(address, length);
}

extern "C" int darwin_uml_vm_unmap_generation(unsigned long generation,
    void *address, unsigned long length)
{
    if (address_domain(address, length) == AddressDomain::guest)
        return darwin_uml_static_vm_unmap_generation(generation, address, length);
    return native_unmap(address, length);
}

extern "C" int darwin_uml_vm_drop(void *address, unsigned long length)
{
    if (address_domain(address, length) == AddressDomain::guest)
        return 0;
    if (native_span(address, length, false) < 0)
        return -1;
    // Every alias sees the same backing pages. There is no private shadow
    // to publish before Linux reuses the frame.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return 0;
}

extern "C" int darwin_uml_vm_sync_from_backing(unsigned long address)
{
    return darwin_uml_vm_drop(reinterpret_cast<void *>(address), page_size);
}

extern "C" int darwin_uml_vm_sync_from_buffer(unsigned long address,
    const void *buffer, unsigned long length)
{
    if (address_domain(reinterpret_cast<void *>(address), length) != AddressDomain::guest)
        return invalid();
    return darwin_uml_static_vm_copy_kernel_write(address, buffer, length);
}

extern "C" int darwin_uml_vm_invalidate_code(unsigned long generation,
    unsigned long address, unsigned long length)
{
    const auto domain = address_domain(reinterpret_cast<void *>(address), length);
    if (domain == AddressDomain::invalid)
        return invalid();
    return domain == AddressDomain::guest
        ? darwin_uml_static_vm_invalidate_code_generation(generation, address, length) : 0;
}

extern "C" int darwin_uml_vm_invalidate_code_frame(unsigned long generation,
    unsigned long address, unsigned long length, int fd, unsigned long long offset)
{
    const auto domain = address_domain(reinterpret_cast<void *>(address), length);
    if (domain == AddressDomain::invalid)
        return invalid();
    return domain == AddressDomain::guest
        ? darwin_uml_static_vm_invalidate_code_frame(generation, address, length, fd, offset) : 0;
}

extern "C" int darwin_uml_vm_invalidate_code_frames(int fd,
    unsigned long long offset, unsigned long long length)
{
    return darwin_uml_static_vm_invalidate_code_frames(fd, offset, length);
}

extern "C" int darwin_uml_vm_discard_if_stale(unsigned long address,
    int fd, unsigned long long offset)
{
    return darwin_uml_static_vm_discard_if_stale(address, fd, offset);
}

extern "C" int darwin_uml_vm_retry_fault(unsigned long address, int execute, int write)
{
    return ConfiguredAddressLayout::is_guest(address)
        ? darwin_uml_static_vm_retry_fault(address, execute, write) : 0;
}

extern "C" int darwin_uml_vm_activate(unsigned long generation)
{
    return darwin_uml_static_vm_activate(generation);
}

extern "C" int darwin_uml_vm_batch_begin(unsigned long generation)
{
    return darwin_uml_static_vm_batch_begin(generation);
}

extern "C" int darwin_uml_vm_batch_end(void)
{
    const int result = darwin_uml_static_vm_batch_end();
    return result == -EAGAIN ? DARWIN_UML_VM_BATCH_REJECTED : result;
}

extern "C" int darwin_uml_vm_walker_lock(unsigned long generation)
{
    return darwin_uml_static_vm_walker_lock(generation);
}

extern "C" int darwin_uml_vm_walker_unlock(unsigned long generation)
{
    return darwin_uml_static_vm_walker_unlock(generation);
}

extern "C" int darwin_uml_vm_destroy(unsigned long generation)
{
    return darwin_uml_static_vm_destroy(generation);
}

extern "C" int darwin_uml_vm_flush_generation(unsigned long generation)
{
    return darwin_uml_static_vm_flush_generation(generation);
}
