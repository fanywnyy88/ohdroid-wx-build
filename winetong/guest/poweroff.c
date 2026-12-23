// SPDX-License-Identifier: GPL-2.0-or-later
// Guest-side orderly poweroff for WineTong.
//
// Installed as /sbin/poweroff in the product rootfs. Two callers use it:
// init calls it after the Weston session ends, and the kernel's
// orderly_poweroff() helper path invokes it when the app sends the mconsole
// "poweroff" command. Both paths run as root and must not depend on the
// guest's init system: the rootfs has systemctl, but systemd is not PID 1.
//
// static because it runs before any package manager or library path is
// trusted; the guest is x86-64, matching the other staged helpers.
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/reboot.h>
#include <unistd.h>

int main(void)
{
    sync();
    if (reboot(RB_POWER_OFF) != 0) {
        fprintf(stderr, "winetong-poweroff: reboot: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}
