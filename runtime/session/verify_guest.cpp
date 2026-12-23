// SPDX-License-Identifier: GPL-2.0-or-later
#include "session_state.h"

#include "uml_darwin_cpu.h"
#include "uml_darwin_host.h"
#include "uml_darwin_memory.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <unistd.h>

namespace uml::ohos {

#if DARWIN_UML_X86_64_USERSPACE_ONLY
int verify_guest_abi(SessionState &session)
{
    constexpr unsigned long Page = DARWIN_UML_GUEST_PAGE_SIZE;
    constexpr unsigned long Code = 0x400000;
    constexpr unsigned long Generation = 1;
    // mov eax,42; syscall. The kernel's bridge expects a CPL 3 CS/SS pair.
    constexpr unsigned char code[] = {0xb8, 42, 0, 0, 0, 0x0f, 0x05};
    const int fd = darwin_uml_open("uml:anonymous-physical-memory", O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0)
        return errno;
    const bool mapped = ftruncate(fd, Page) == 0 &&
        pwrite(fd, code, sizeof(code), 0) == sizeof(code) &&
        darwin_uml_vm_map_generation(Generation, reinterpret_cast<void *>(Code), fd,
            0, Page, PROT_READ | PROT_EXEC, 1, 0) == 0;
    darwin_uml_close(fd);
    if (!mapped || darwin_uml_vm_activate(Generation) != 0)
        return EIO;

    darwin_uml_guest_registers regs{};
    darwin_uml_guest_fp_registers fp{};
    unsigned long tls = 0;
    regs.pc = Code;
    regs.fpmr = 0x002b00330000ULL;
    const auto enter = [&] { return darwin_uml_enter_guest(&regs, &fp, sizeof(fp), Generation, &tls); };
    if (enter() != DARWIN_UML_EVENT_SYSCALL || regs.x[0] != 42 || regs.pc != Code + sizeof(code))
        return EPROTO;
    session.request_stop();
    regs.pc = Code;
    return enter() == DARWIN_UML_EVENT_STOP ? 0 : EPROTO;
}
#else
int verify_guest_abi(SessionState &session)
{
    constexpr unsigned long Page = DARWIN_UML_GUEST_PAGE_SIZE;
    constexpr unsigned long Code = 0x400000;
    constexpr unsigned long Data = 0x500000;
    constexpr unsigned long Generation = 1;
    // MRS TPIDR_EL0, ADD #7, MSR TPIDR_EL0, SVC, STR X0,[X1], FADD D0,D0,D0, SVC.
    constexpr std::uint32_t code[] = {0xd53bd040, 0x91001c00, 0xd51bd040, 0xd4000001,
        0xf9000020, 0x1e602800, 0xd4000001};
    const int fd = darwin_uml_open("uml:anonymous-physical-memory", O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0)
        return errno;
    const bool mapped = ftruncate(fd, 2 * Page) == 0 &&
        pwrite(fd, code, sizeof(code), 0) == sizeof(code) &&
        darwin_uml_vm_map_generation(Generation, reinterpret_cast<void *>(Code), fd,
            0, Page, PROT_READ | PROT_EXEC, 1, 0) == 0 &&
        darwin_uml_vm_map_generation(Generation, reinterpret_cast<void *>(Data), fd,
            Page, Page, PROT_READ, 0, 0) == 0;
    darwin_uml_close(fd);
    if (!mapped || darwin_uml_vm_activate(Generation) != 0)
        return EIO;

    struct Tail {
        darwin_uml_guest_fp_registers fp;
        darwin_uml_guest_sme_registers sme;
    } tail{};
    static_assert(sizeof(tail) == DARWIN_UML_ABI_GUEST_ARM64_TAIL_SIZE);
    darwin_uml_guest_registers regs{};
    unsigned long tls = 0x1234;
    regs.x[1] = Data;
    regs.pc = Code;
    regs.fp = 0x123456;
    regs.lr = 0x789abc;
    regs.sp = 0x800000;
    const auto enter = [&] { return darwin_uml_enter_guest(&regs, &tail.fp, sizeof(tail), Generation, &tls); };
    if (enter() != DARWIN_UML_EVENT_SYSCALL || regs.x[0] != 0x123b || tls != 0x123b ||
        regs.pc != Code + 16 || regs.fp != 0x123456 || regs.lr != 0x789abc || regs.sp != 0x800000)
        return EPROTO;
    if (enter() != DARWIN_UML_EVENT_FAULT || regs.pc != Code + 16 || regs.fault.address != Data ||
        regs.fault.trap_number != DARWIN_UML_FAULT_PAGE || regs.fault.error_code != DARWIN_UML_FAULT_WRITE)
        return EPROTO;
    regs.pc = Code + 20;
    const double initial = 1.25;
    std::memcpy(tail.fp.vectors[0], &initial, sizeof(initial));
    if (enter() != DARWIN_UML_EVENT_SYSCALL || regs.pc != Code + 28)
        return EPROTO;
    double actual;
    std::memcpy(&actual, tail.fp.vectors[0], sizeof(actual));
    if (actual != 2.5)
        return EPROTO;
    regs.pc = Code + 1;
    if (enter() != DARWIN_UML_EVENT_PC_ALIGNMENT || regs.fault.address != Code + 1)
        return EPROTO;
    regs.pc = DARWIN_UML_SIGRETURN_TRAMPOLINE;
    if (enter() != DARWIN_UML_EVENT_SYSCALL || regs.x[8] != DARWIN_UML_NR_RT_SIGRETURN ||
        regs.pc != DARWIN_UML_SIGRETURN_TRAMPOLINE + 4)
        return EPROTO;
    darwin_uml_guest_shutdown(DARWIN_UML_SHUTDOWN_POWER_OFF, nullptr);
    if (session.shutdown_kind.load() != DARWIN_UML_SHUTDOWN_POWER_OFF ||
        darwin_uml_stop_requested() || darwin_uml_stop_fd() != session.stop_fd)
        return EPROTO;
    session.request_stop();
    session.request_stop();
    eventfd_t count = 0;
    regs.pc = Code;
    if (!darwin_uml_stop_requested() || eventfd_read(session.stop_fd, &count) < 0 ||
        count != 1 || enter() != DARWIN_UML_EVENT_STOP)
        return EPROTO;
    return 0;
}
#endif

} // namespace uml::ohos
