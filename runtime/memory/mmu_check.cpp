// SPDX-License-Identifier: GPL-2.0-or-later
#include "memory_bridge.h"
#include "uml/tlb_sync_ranges.h"
#include "uml_darwin_host.h"
#include "uml_darwin_memory.h"
#include "uml_darwin_static_mmu.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

#ifdef __OHOS__
#include <AbilityKit/native_child_process.h>
#include <hilog/log.h>
#endif

namespace {

void check(bool success, const char *expression, int line)
{
    if (success)
        return;
    const int error = errno;
#ifdef __OHOS__
    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLPoC",
        "mmu_check failed line=%{public}d errno=%{public}d check=%{public}s",
        line, error, expression);
#else
    fprintf(stderr, "MMU check failed at line %d with errno %d: %s\n", line, error, expression);
#endif
    std::abort();
}

#define CHECK(expression) check((expression), #expression, __LINE__)

constexpr size_t Page = 4096;
constexpr size_t WindowLength = 16 * Page;
constexpr unsigned long First = 7;
constexpr unsigned long Second = 8;
constexpr unsigned long GuestAddress = 0x10000;
constexpr unsigned long PendingAddress = GuestAddress + Page;

unsigned char *translate(unsigned long generation, unsigned long address,
                         darwin_uml_static_access access)
{
    void *data = nullptr;
    CHECK(darwin_uml_static_vm_translate(generation, address, access, &data) ==
           DARWIN_UML_STATIC_TRANSLATED);
    CHECK(data);
    return static_cast<unsigned char *>(data);
}

void check_data_permissions(const void *address)
{
    FILE *maps = fopen("/proc/self/maps", "r");
    CHECK(maps);
    unsigned long start, end;
    char line[512], permissions[5]{};
    bool found = false;
    while (fgets(line, sizeof(line), maps)) {
        if (sscanf(line, "%lx-%lx %4s", &start, &end, permissions) == 3 &&
            reinterpret_cast<unsigned long>(address) >= start &&
            reinterpret_cast<unsigned long>(address) < end) {
            found = true;
            break;
        }
    }
    fclose(maps);
    CHECK(found && permissions[2] == '-');
}

void check_mmu(const char *sandbox)
{
    auto *window = static_cast<unsigned char *>(mmap(reinterpret_cast<void *>(0x1000000000UL),
        WindowLength, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0));
    CHECK(window != MAP_FAILED);
    CHECK(mprotect(window, Page, PROT_READ | PROT_WRITE) == 0);
    window[0] = 0x31;
    CHECK(mprotect(window, Page, PROT_READ) == 0);
    CHECK(uml_ohos_memory_begin(window, WindowLength, Page, sandbox) == 0);
    CHECK(uml_ohos_memory_begin(window, WindowLength, Page, sandbox) == -1 && errno == EBUSY);

    const int fd = darwin_uml_open("uml:anonymous-physical-memory", O_RDWR | O_CLOEXEC, 0600);
    CHECK(fd >= 0 && ftruncate(fd, 4 * Page) == 0);
    CHECK(darwin_uml_vm_map(window, fd, 0, Page, PROT_READ, 0, 0) == -1 && errno == EPERM);
    CHECK(darwin_uml_vm_unmap(window, Page) == -1 && errno == EPERM);
    CHECK(darwin_uml_vm_protect(window, Page, PROT_WRITE) == -1 && errno == EPERM);
    CHECK(window[0] == 0x31);
    auto *linear = window + Page;
    auto *kernel_alias = window + 4 * Page;
    CHECK(darwin_uml_vm_map(linear, fd, 0, 2 * Page, PROT_READ | PROT_WRITE, 0, 0) == 0);
    CHECK(darwin_uml_vm_map(kernel_alias, fd, 0, Page,
                            PROT_READ | PROT_WRITE | PROT_EXEC, 0, 0) == 0);
    check_data_permissions(kernel_alias);
    // Distinct virtual addresses can refer to the same file page. Preserve
    // the order of the actual mapping accesses across compiler optimizations.
    auto *linear_bytes = static_cast<volatile unsigned char *>(linear);
    auto *alias_bytes = static_cast<volatile unsigned char *>(kernel_alias);
    linear_bytes[0] = 0x11;
    linear_bytes[Page] = 0x22;
    CHECK(alias_bytes[0] == 0x11);

    auto *address = reinterpret_cast<void *>(GuestAddress);
    auto *pending = reinterpret_cast<void *>(PendingAddress);
    CHECK(darwin_uml_vm_walker_lock(First) == 0);
    CHECK(darwin_uml_vm_batch_begin(First) == 0);
    CHECK(darwin_uml_vm_map_generation(First, address, fd, 0, Page,
                                       PROT_READ | PROT_WRITE | PROT_EXEC, 1, 1) == 0);
    CHECK(darwin_uml_vm_batch_end() == 0);
    CHECK(darwin_uml_vm_walker_unlock(First) == 0);
    CHECK(darwin_uml_vm_map_generation(Second, address, fd, Page, Page, PROT_READ, 0, 0) == 0);
    CHECK(*translate(First, GuestAddress, DARWIN_UML_STATIC_READ) == 0x11);
    CHECK(*translate(Second, GuestAddress, DARWIN_UML_STATIC_READ) == 0x22);
    check_data_permissions(translate(First, GuestAddress, DARWIN_UML_STATIC_EXECUTE));

    CHECK(darwin_uml_vm_activate(First) == 0);
    const unsigned char replacement = 0x42;
    CHECK(darwin_uml_vm_sync_from_buffer(GuestAddress, &replacement, 1) == 0);
    CHECK(linear_bytes[0] == replacement && alias_bytes[0] == replacement);
    void *code;
    struct darwin_uml_static_code_page_stamp before{}, after{};
    CHECK(darwin_uml_static_vm_code_page(First, GuestAddress, &code, &before) == 0);
    CHECK(darwin_uml_vm_invalidate_code(First, GuestAddress, Page) == 0);
    CHECK(darwin_uml_static_vm_code_page_stamp(code, &after) == 0);
    CHECK(after.identity == before.identity && after.version > before.version);

    CHECK(darwin_uml_vm_walker_lock(First) == 0);
    CHECK(darwin_uml_vm_batch_begin(First) == 0);
    CHECK(darwin_uml_vm_map_generation(First, pending, fd, Page, Page, PROT_READ, 0, 0) == 0);
    std::thread invalidate([&] {
        CHECK(darwin_uml_vm_unmap_generation(First, address, Page) == 0);
    });
    invalidate.join();
    CHECK(darwin_uml_vm_batch_end() == DARWIN_UML_VM_BATCH_REJECTED);
    CHECK(darwin_uml_vm_walker_unlock(First) == 0);
    CHECK(darwin_uml_vm_retry_fault(PendingAddress, 0, 0) == 0);
    CHECK(darwin_uml_vm_retry_fault(GuestAddress, 0, 0) == 0);
    CHECK(*translate(Second, GuestAddress, DARWIN_UML_STATIC_READ) == 0x22);
    CHECK(darwin_uml_vm_destroy(Second) == 0);
    CHECK(darwin_uml_vm_unmap(kernel_alias, Page) == 0);

    uml_ohos_memory_end();
    CHECK(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
    CHECK(munmap(window, WindowLength) == 0);
    window = static_cast<unsigned char *>(mmap(reinterpret_cast<void *>(0x1000000000UL),
        WindowLength, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0));
    CHECK(window != MAP_FAILED);
    CHECK(uml_ohos_memory_begin(window, WindowLength, 0, sandbox) == 0);
    void *data = nullptr;
    CHECK(darwin_uml_static_vm_translate(First, GuestAddress, DARWIN_UML_STATIC_READ, &data) ==
           DARWIN_UML_STATIC_UNMAPPED);
    uml_ohos_memory_end();
    CHECK(munmap(window, WindowLength) == 0);
}

} // namespace

#ifdef __OHOS__
extern "C" __attribute__((visibility("default"))) void UmlMmuCheckMain(NativeChildProcess_Args args)
{
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLPoC", "mmu_check started");
    check_mmu(args.entryParams);
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLPoC", "mmu_check passed=1");
}
#else
int main()
{
    check_mmu("/tmp");
    puts("Verified native aliases, guest generations, code invalidation and MMU batch rejection");
}
#endif
