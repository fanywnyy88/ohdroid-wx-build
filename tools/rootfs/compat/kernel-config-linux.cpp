// SPDX-License-Identifier: GPL-2.0-or-later
// Select storage and networking checks from the pinned Kernarium probe.
#define main kernarium_kernel_config_main
#include "kernel_config_probe.cpp"
#undef main

int main()
{
    if (geteuid() != 0) {
        std::fprintf(stderr, "kernel configuration probe requires guest root\n");
        return 125;
    }
    check_multicast();
    check_rds();
    check_no_rds_listener();
    check_sysv(true);
    check_nfs(true);
    check_other_filesystems(true);
    check_sctp(true);
    check_virtio_drivers();
    check_vsock_loopback();
    check_macvlan();
    check_xfrm_spi(false);
    check_ra_rt_table();
    std::printf("linux: %d failure(s)\n", failures);
    return failures;
}
