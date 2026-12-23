// SPDX-License-Identifier: GPL-2.0-or-later
#include "a64_host.h"
#include "cpu/arm64/engine_adapters.hpp"
#include "cpu/arm64/gadgets/gadget_entry.hpp"
#include "cpu/arm64/id_registers.hpp"
#include "cpu/gadget_pmr.hpp"
#include "memory/static_guest_memory.hpp"
#include "memory_bridge.h"
#include "uml_darwin_host.h"
#include "uml_darwin_memory.h"
#include "uml_darwin_static_mmu.h"

#include <AbilityKit/native_child_process.h>
#include <hilog/log.h>

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
extern const std::byte uml_a64_check_begin[], uml_a64_check_end[], uml_a64_check_store[];
extern const std::byte uml_a64_check_fp[], uml_a64_check_exclusive[], uml_a64_check_sme[];
extern const std::byte uml_a64_check_value[], uml_a64_check_alternate[], uml_a64_check_alternate_end[];
extern const std::byte uml_a64_check_replacement[];
}

namespace {

using uml::cpu::ExitReason;
using uml::memory::MemoryAccess;

constexpr std::size_t Page = DARWIN_UML_GUEST_PAGE_SIZE;
constexpr std::uintptr_t Code = 0x400000;
constexpr std::uintptr_t Data = 0x500000;
constexpr unsigned long First = 41;
constexpr unsigned long Second = 42;

void check(bool condition, const char *expression, int line)
{
    if (condition)
        return;
    OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "UMLPoC", "a64_executor_check failed at %{public}d: %{public}s",
        line, expression);
    std::abort();
}

#define CHECK(condition) check((condition), #condition, __LINE__)

std::size_t distance(const std::byte *start, const std::byte *end)
{
    return reinterpret_cast<std::uintptr_t>(end) - reinterpret_cast<std::uintptr_t>(start);
}

std::uintptr_t entry(const std::byte *label)
{
    return Code + distance(uml_a64_check_begin, label);
}

void check_permissions(const void *address, const char *expected)
{
    auto *file = std::fopen("/proc/self/maps", "r");
    CHECK(file != nullptr);
    const auto pointer = reinterpret_cast<std::uintptr_t>(address);
    char line[512], permissions[5]{};
    unsigned long start, end;
    bool matches = false;
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::sscanf(line, "%lx-%lx %4s", &start, &end, permissions) == 3 &&
            pointer >= start && pointer < end) {
            matches = std::strncmp(permissions, expected, 3) == 0;
            break;
        }
    }
    std::fclose(file);
    CHECK(matches);
}

void check_scratch()
{
    namespace pmr = uml::cpu::gadget_pmr;
    alignas(64) std::array<std::byte, 64> storage{};
    pmr::monotonic_buffer_resource scratch{storage.data(), storage.size()};
    auto *initial = scratch.allocate(11, 16);
    CHECK(initial == storage.data());
    check_permissions(initial, "rw-");
    auto *spill = static_cast<std::byte *>(scratch.allocate(257, 128));
    CHECK(reinterpret_cast<std::uintptr_t>(spill) % 128 == 0);
    check_permissions(spill, "rw-");
    spill[256] = std::byte{0x43};
    scratch.release();
    CHECK(scratch.allocate(11, 16) == initial);
}

std::array<std::uint64_t, 2> host_fp()
{
    std::array<std::uint64_t, 2> state{};
    asm volatile("mrs %0, fpcr\n\tmrs %1, fpsr" : "=r"(state[0]), "=r"(state[1]) : : "memory");
    return state;
}

void check_execution(const char *sandbox)
{
    const auto *caps = uml::ohos::a64_host_capabilities();
    CHECK(caps != nullptr);
    const auto hwcap = uml::cpu::arm64::detail::guest_hwcaps(*caps);
    CHECK((hwcap[0] & ((1UL << 8) | 3UL)) == ((1UL << 8) | 3UL));
    CHECK((hwcap[0] & (1UL << 22)) == 0 && (hwcap[1] & (1UL << 23)) == 0);

    constexpr auto length = 4 * Page;
    auto *ram = static_cast<std::byte *>(mmap(reinterpret_cast<void *>(0x1000000000UL),
        length, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    CHECK(ram != MAP_FAILED);
    CHECK(uml_ohos_memory_begin(ram, length, 0, sandbox) == 0);
    const int fd = darwin_uml_open("uml:anonymous-physical-memory", O_RDWR | O_CLOEXEC, 0600);
    CHECK(fd >= 0 && ftruncate(fd, length) == 0);
    CHECK(darwin_uml_vm_map(ram, fd, 0, length, PROT_READ | PROT_WRITE, 0, 0) == 0);
    std::memcpy(ram, uml_a64_check_begin, distance(uml_a64_check_begin, uml_a64_check_end));
    const auto alternate_offset = entry(uml_a64_check_value) - Code;
    std::memcpy(ram + Page + alternate_offset, uml_a64_check_alternate,
        distance(uml_a64_check_alternate, uml_a64_check_alternate_end));

    constexpr std::uint64_t across_pages = 0x2233445500100200ULL;
    constexpr std::uintptr_t destination = Data + 16;
    constexpr std::uintptr_t exclusive = Data + Page + 32;
    const std::uint64_t exclusive_value = 100;
    std::memcpy(ram + 3 * Page - 4, &across_pages, sizeof(across_pages));
    std::memcpy(ram + 3 * Page + 32, &exclusive_value, sizeof(exclusive_value));
    const auto map = [&](unsigned long generation, std::uintptr_t guest,
                        std::size_t offset, int protection) {
        CHECK(darwin_uml_vm_map_generation(generation, reinterpret_cast<void *>(guest), fd, offset,
            Page, protection, (protection & PROT_EXEC) != 0, (protection & PROT_WRITE) != 0) == 0);
    };
    map(First, Code, 0, PROT_READ | PROT_WRITE | PROT_EXEC);
    map(Second, Code, Page, PROT_READ | PROT_EXEC);
    map(First, Data, 2 * Page, PROT_READ);
    map(First, Data + Page, 3 * Page, PROT_READ | PROT_WRITE);

    void *fetch = nullptr;
    CHECK(darwin_uml_static_vm_translate(First, Code, DARWIN_UML_STATIC_EXECUTE, &fetch) == 0);
    check_permissions(fetch, "rw-");
    check_permissions(reinterpret_cast<const void *>(uml::cpu::arm64::gadgets::uml_arm64_gadget_enter), "r-x");

    auto engine = uml::cpu::arm64::detail::make_gadget_engine({.host_capabilities = *caps});
    CHECK(engine->kind() == uml::cpu::EngineKind::gadgets);
    uml::memory::StaticGuestMemory memory;
    uml::cpu::arm64::CpuState cpu{};
    const auto run = [&](unsigned long generation, std::size_t budget = 64) {
        CHECK(darwin_uml_vm_activate(generation) == 0);
        uml::cpu::ExecutionRequest request{.cpu = cpu, .memory = memory, .translated_memory = &memory,
            .generation = generation, .instruction_budget = budget};
        return engine->run(request);
    };

    cpu.pc = Code;
    cpu.registers[1] = Data + Page - 4;
    cpu.registers[2] = 1;
    cpu.registers[5] = destination;
    const auto denied = run(First);
    CHECK(denied.reason == ExitReason::memory_fault && denied.fault.access == MemoryAccess::write);
    CHECK(denied.fault.address == destination && cpu.pc == entry(uml_a64_check_store));
    CHECK(cpu.registers[0] == across_pages + 7);
    map(First, Data, 2 * Page, PROT_READ | PROT_WRITE);
    CHECK(run(First).reason == ExitReason::system_call);
    std::uint64_t stored = 0;
    std::memcpy(&stored, ram + 2 * Page + 16, sizeof(stored));
    CHECK(stored == across_pages + 7);

    cpu.pc = entry(uml_a64_check_fp);
    cpu.registers[0] = std::bit_cast<std::uint64_t>(1.5);
    cpu.fpcr = 1U << 22;
    const auto fp_before = host_fp();
    CHECK(run(First).reason == ExitReason::system_call);
    CHECK(cpu.registers[0] == std::bit_cast<std::uint64_t>(3.0) && host_fp() == fp_before);

    cpu.pc = entry(uml_a64_check_exclusive);
    cpu.registers[6] = exclusive;
    const auto prefix = run(First, 1);
    CHECK(prefix.reason == ExitReason::instruction_budget && prefix.retired_instructions == 2);
    CHECK(cpu.exclusive_key != 0 && cpu.pc == entry(uml_a64_check_exclusive) + 8);
    CHECK(darwin_uml_vm_unmap_generation(First, reinterpret_cast<void *>(Data + Page), Page) == 0);
    map(First, Data + Page, 3 * Page, PROT_READ | PROT_WRITE);
    CHECK(run(First).reason == ExitReason::system_call);
    CHECK(cpu.registers[10] == 0 && cpu.registers[0] == exclusive_value + 1);

    cpu.pc = entry(uml_a64_check_sme);
    CHECK(run(First).reason == ExitReason::illegal_instruction && cpu.pc == entry(uml_a64_check_sme));
    cpu.pc = entry(uml_a64_check_value);
    CHECK(run(First).reason == ExitReason::system_call && cpu.registers[0] == 11);
    cpu.pc = entry(uml_a64_check_value);
    CHECK(run(Second).reason == ExitReason::system_call && cpu.registers[0] == 17);
    std::memcpy(ram + alternate_offset, uml_a64_check_replacement, sizeof(std::uint32_t));
    CHECK(darwin_uml_vm_invalidate_code(First, Code, Page) == 0);
    cpu.pc = entry(uml_a64_check_value);
    CHECK(run(First).reason == ExitReason::system_call && cpu.registers[0] == 29);
    engine.reset();
    uml_ohos_memory_end();
    CHECK(munmap(ram, length) == 0);
}

} // namespace

extern "C" __attribute__((visibility("default")))
void UmlA64ExecutorCheckMain(NativeChildProcess_Args args)
{
    check_scratch();
    CHECK(args.entryParams != nullptr && args.entryParams[0] != '\0');
    check_execution(args.entryParams);
    OH_LOG_Print(LOG_APP, LOG_INFO, 0, "UMLPoC", "a64_executor_check passed=1");
}
