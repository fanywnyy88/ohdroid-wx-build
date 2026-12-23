/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define main ctl_regression_unused
#include "ctl-client.c"
#undef main

int main(int argc, char **argv)
{
    struct winetong_ctl_header reply;
    uint8_t state = WINETONG_CTL_TASK_RUNNING;
    int32_t pid = 0, status = -1;
    if (argc < 6) return 2;
    g_unix_path = "/run/winetong/tropics-test.sock";
    const uint32_t id = (uint32_t)strtoul(argv[1], NULL, 10);
    const uint16_t renderer = (uint16_t)strtoul(argv[2], NULL, 10);
    if (renderer != WINETONG_CTL_RENDERER_DXVK && renderer != WINETONG_CTL_RENDERER_OPENGL) return 2;
    int fd = open_conn();
    if (fd < 0) return 3;
    const int sent = do_launch_options(fd, id, WINETONG_CTL_DRIVE_C, argv[4],
        (const char *const *)(argv + 5), argv[3], renderer, &reply, &pid);
    close(fd);
    if (sent != 0 || reply.status != WINETONG_CTL_STATUS_OK || pid < 1) return 4;
    printf("WINETONG_TROPICS_LAUNCH id=%u renderer=%u linux_pid=%d\n", id, renderer, pid);
    fflush(stdout);
    if (poll_task(id, WINETONG_CTL_TASK_RUNNING, 225, &state, &status) != 0) return 5;
    printf("WINETONG_TROPICS_EXIT id=%u state=%u status=%d\n", id, state, status);
    return state != WINETONG_CTL_TASK_EXITED || status != 0;
}
