// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "session_relay.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

enum { relay_chunk_bytes = 8192 };

static int write_all(int fd, int app_fd, const unsigned char *buffer, size_t size)
{
    size_t done = 0;

    while (done < size) {
        const ssize_t sent = send(fd, buffer + done, size - done, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent < 0 && errno == EINTR)
            continue;
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd ready[] = {
                {.fd = fd, .events = POLLOUT},
                {.fd = app_fd, .events = POLLRDHUP},
            };
            int result;
            do {
                result = poll(ready, 2, -1);
            } while (result < 0 && errno == EINTR);
            if (result > 0 && !ready[1].revents)
                continue;
            return -1;
        }
        if (sent <= 0)
            return -1;
        done += (size_t)sent;
    }
    return 0;
}

/* One 8 KiB chunk from fd to peer; 0 on progress, nonzero on EOF or error. */
static int move_once(int fd, int peer, int app_fd, unsigned char *buffer)
{
    ssize_t moved;
    do {
        moved = recv(fd, buffer, relay_chunk_bytes, MSG_DONTWAIT);
    } while (moved < 0 && errno == EINTR);
    if (moved < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : -1;
    if (moved == 0)
        return -1;
    return write_all(peer, app_fd, buffer, (size_t)moved) == 0 ? 0 : -1;
}

/* The closing side may still be owed one chunk by its peer. */
static void drain_once(int fd, int peer, int app_fd, unsigned char *buffer)
{
    ssize_t moved;
    do {
        moved = recv(fd, buffer, relay_chunk_bytes, MSG_DONTWAIT);
    } while (moved < 0 && errno == EINTR);
    if (moved > 0)
        (void)write_all(peer, app_fd, buffer, (size_t)moved);
}

static void pump(int app_fd, int guest_fd, unsigned char *buffer)
{
    for (;;) {
        struct pollfd fds[2] = {
            {.fd = app_fd, .events = POLLIN, .revents = 0},
            {.fd = guest_fd, .events = POLLIN, .revents = 0},
        };
        int ready;
        do {
            ready = poll(fds, 2, -1);
        } while (ready < 0 && errno == EINTR);
        if (ready <= 0)
            return;
        /* POLLNVAL is defensive: the pump owns both fds exclusively, but a
         * bad descriptor must end the pump the same way POLLERR does. */
        if ((fds[0].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) &&
            move_once(app_fd, guest_fd, app_fd, buffer)) {
            drain_once(guest_fd, app_fd, app_fd, buffer);
            return;
        }
        if ((fds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) &&
            move_once(guest_fd, app_fd, app_fd, buffer)) {
            drain_once(app_fd, guest_fd, app_fd, buffer);
            return;
        }
    }
}

/* True once the app's end is closed; a readable descriptor with pending
 * bytes stays open so the next connection can carry them. */
static int app_closed(int fd, int timeout_ms)
{
    struct pollfd watch = {.fd = fd, .events = POLLRDHUP};
    int ready;
    do {
        ready = poll(&watch, 1, timeout_ms);
    } while (ready < 0 && errno == EINTR);
    return ready > 0 && (watch.revents & (POLLRDHUP | POLLHUP | POLLERR | POLLNVAL));
}

/* Wait until the app has a frame to send. Connecting before the first frame
 * would race the guest's virtio-vsock probe and every failed attempt costs a
 * host connection slot. */
static int wait_for_app(int fd)
{
    for (;;) {
        struct pollfd watch = {.fd = fd, .events = POLLIN};
        int ready;
        do {
            ready = poll(&watch, 1, -1);
        } while (ready < 0 && errno == EINTR);
        if (ready <= 0)
            return -1;
        if (watch.revents & (POLLRDHUP | POLLHUP | POLLERR | POLLNVAL))
            return -1;
        if (watch.revents & POLLIN)
            return 0;
    }
}

static void *pump_thread(void *argument)
{
    struct uml_session_relay *relay = argument;
    const struct uml_session_relay_config *config = &relay->config;
    const int app_fd = config->app_fd;
    unsigned char buffer[relay_chunk_bytes];

    /* Connect on demand and reconnect after a guest-side close; the request
     * protocol recovers through its request ids. */
    for (;;) {
        if (wait_for_app(app_fd))
            break;
        const int guest_fd = config->connect_fn(config->port, config->timeout_ms, app_fd);
        if (guest_fd < 0) {
            if (guest_fd == -ECANCELED || app_closed(app_fd, 0))
                break;
            if (app_closed(app_fd, 500))
                break;
            continue;
        }
        pump(app_fd, guest_fd, buffer);
        close(guest_fd);
    }
    (void)shutdown(app_fd, SHUT_RDWR);
    return NULL;
}

int uml_session_relay_start(struct uml_session_relay *relay, const struct uml_session_relay_config *config)
{
    if (!relay || relay->started || !config || config->app_fd < 0 || !config->connect_fn)
        return EINVAL;
    relay->config = *config;
    relay->config.app_fd = fcntl(config->app_fd, F_DUPFD_CLOEXEC, 3);
    if (relay->config.app_fd < 0)
        return errno;
    const int error = pthread_create(&relay->thread, NULL, pump_thread, relay);
    if (error) {
        close(relay->config.app_fd);
        return error;
    }
    relay->started = 1;
    return 0;
}

void uml_session_relay_stop(struct uml_session_relay *relay)
{
    if (!relay->started)
        return;
    (void)shutdown(relay->config.app_fd, SHUT_RDWR);
    pthread_join(relay->thread, NULL);
    close(relay->config.app_fd);
    relay->started = 0;
}
