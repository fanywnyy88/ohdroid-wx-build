// SPDX-License-Identifier: GPL-2.0-or-later
// Use the pinned Kernarium configuration checks and exercise the Linux
// checkpoint/restore interfaces in a disposable guest PID namespace.
#define main kernarium_kernel_config_main
#include "kernel_config_probe.cpp"
#undef main

#include <linux/kcmp.h>
#include <linux/prctl.h>

namespace {

void check_checkpoint_map()
{
    unsigned size = 0;
    const int result = prctl(PR_SET_MM, PR_SET_MM_MAP_SIZE,
        reinterpret_cast<unsigned long>(&size), 0UL, 0UL);
    report("checkpoint-map-size", result == 0 && size == sizeof(prctl_mm_map),
        "PR_SET_MM_MAP_SIZE=" + std::to_string(size) + ", expected " +
        std::to_string(sizeof(prctl_mm_map)));
}

void check_checkpoint_files()
{
    const int first = open("/dev/null", O_RDONLY | O_CLOEXEC);
    const int duplicate = first < 0 ? -1 : dup(first);
    const int separate = open("/dev/null", O_RDONLY | O_CLOEXEC);
    long shared = -1, distinct = -1;
    if (duplicate >= 0 && separate >= 0) {
        const pid_t self = getpid();
        shared = syscall(SYS_kcmp, self, self, KCMP_FILE, first, duplicate);
        distinct = syscall(SYS_kcmp, self, self, KCMP_FILE, first, separate);
    }
    report("checkpoint-kcmp", shared == 0 && distinct > 0,
        "shared file description=" + std::to_string(shared) +
        ", separate file descriptions=" + std::to_string(distinct));
    for (int descriptor : {first, duplicate, separate})
        if (descriptor >= 0)
            close(descriptor);
}

void check_checkpoint_pid()
{
    // A fresh namespace has no competing fork and keeps the write away from
    // the booted guest's main PID allocator. main() requires its PID 1.
    if (!write_text("/proc/sys/kernel/ns_last_pid", "317\n")) {
        report("checkpoint-ns-last-pid", false, errno_text(errno));
        return;
    }
    const pid_t child = fork();
    if (child == 0)
        _exit(0);
    int status = 0;
    const bool reaped = child > 0 && waitpid(child, &status, 0) == child;
    report("checkpoint-ns-last-pid", child == 318 && reaped && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "first child after setting ns_last_pid=317 has PID " + std::to_string(child));
}

} // namespace

int main()
{
    if (geteuid() != 0 || getpid() != 1) {
        std::fprintf(stderr, "hardening probe requires root as PID 1 in a fresh guest PID namespace\n");
        return 125;
    }
    check_hardening_config(false);
    check_stack_config();
    check_checkpoint_map();
    check_checkpoint_files();
    check_checkpoint_pid();
    std::printf("linux-hardening: %d failure(s)\n", failures);
    return failures;
}
