/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UML_OHOS_CTL_IO_H
#define UML_OHOS_CTL_IO_H

/* Exact-transfer helpers for WineTong control frames. The guest service and
 * the guest-side test clients both run over stream sockets, so every transfer
 * loops until the full length moved or the peer is gone. */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

/* Reads exactly len bytes. Returns 0 on success, -1 on error, EOF or a short
 * transfer; callers treat every nonzero result as end of connection. */
static inline int ctl_read_exact(int fd, uint8_t *buf, size_t len)
{
    size_t done = 0;

    while (done < len) {
        ssize_t n = recv(fd, buf + done, len - done, 0);
        if (n == 0)
            return -1;
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

/* Writes exactly len bytes. Returns 0 on success, -1 on error. MSG_NOSIGNAL
 * turns a vanished peer into an EPIPE return instead of a process kill. */
static inline int ctl_write_exact(int fd, const uint8_t *buf, size_t len)
{
    size_t done = 0;

    while (done < len) {
        ssize_t n = send(fd, buf + done, len - done, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

#endif
