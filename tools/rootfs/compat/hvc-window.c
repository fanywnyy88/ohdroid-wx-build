// SPDX-License-Identifier: GPL-2.0-or-later
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

int main(void)
{
    if (!isatty(STDIN_FILENO) || tcgetpgrp(STDIN_FILENO) != getpgrp()) {
        fputs("run in the foreground on the guest terminal\n", stderr);
        return 1;
    }
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGWINCH);
    if (sigprocmask(SIG_BLOCK, &signals, NULL) != 0)
        return 1;
    struct winsize size;
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &size) != 0)
        return 1;
    printf("ULIX_HVC_READY rows=%u columns=%u\n", size.ws_row, size.ws_col);
    fflush(stdout);
    struct timespec limit = {30, 0};
    if (sigtimedwait(&signals, NULL, &limit) != SIGWINCH) {
        perror("wait SIGWINCH");
        return 1;
    }
    struct winsize next;
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &next) != 0 || !next.ws_row || !next.ws_col ||
        (size.ws_row == next.ws_row && size.ws_col == next.ws_col))
        return 1;
    printf("ULIX_HVC_RESIZED rows=%u columns=%u\n", next.ws_row, next.ws_col);
    return 0;
}
