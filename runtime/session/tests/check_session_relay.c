/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Build-machine checks for the control stream relay. See check.sh. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "session_relay.h"

#define TRANSFER_BYTES (1024 * 1024)
#define WAIT_SECONDS 5

static int checks;
static int failures;
/* Set by the fake connect_fn from the relay thread; the cases poll for it.
 * Relaxed atomics keep the cross-thread access free of a data race. */
static atomic_int guest_end;
static atomic_uint recorded_port;
static atomic_uint recorded_timeout;
static atomic_uint connection_attempts;

static unsigned char pattern_a[TRANSFER_BYTES], pattern_b[TRANSFER_BYTES];
static unsigned char received_a[TRANSFER_BYTES], received_b[TRANSFER_BYTES];

static void report(const char *name, int ok)
{
    checks++;
    if (ok) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s\n", name);
    failures++;
}

static void apply_timeouts(int fd)
{
    struct timeval tv;

    tv.tv_sec = WAIT_SECONDS;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static int make_pair(int pair[2])
{
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
        return -1;
    apply_timeouts(pair[0]);
    apply_timeouts(pair[1]);
    return 0;
}

/* Hands the relay one end of a fresh socketpair as a stand-in guest stream. */
static int connect_fake(unsigned int port, unsigned int timeout_ms, int cancel_fd)
{
    int pair[2];

    (void)cancel_fd;
    atomic_store_explicit(&recorded_port, port, memory_order_relaxed);
    atomic_store_explicit(&recorded_timeout, timeout_ms, memory_order_relaxed);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
        return -errno;
    atomic_store(&guest_end, pair[0]);
    return pair[1];
}

static int connect_refused(unsigned int port, unsigned int timeout_ms, int cancel_fd)
{
    if (atomic_fetch_add(&connection_attempts, 1) == 0)
        return -ECONNREFUSED;
    return connect_fake(port, timeout_ms, cancel_fd);
}

static int wait_guest_end(void)
{
    int round;

    for (round = 0; round < WAIT_SECONDS * 100; ++round) {
        const struct timespec pause = {.tv_sec = 0, .tv_nsec = 10 * 1000 * 1000};
        const int fd = atomic_load(&guest_end);
        if (fd >= 0)
            return fd;
        nanosleep(&pause, NULL);
    }
    return -1;
}

static void fill_pattern(unsigned char *buffer, size_t size, unsigned int seed)
{
    size_t i;

    for (i = 0; i < size; ++i) {
        seed = seed * 1664525u + 1013904223u;
        buffer[i] = (unsigned char)(seed >> 24);
    }
}

static int write_all(int fd, const unsigned char *buffer, size_t size)
{
    size_t done = 0;

    while (done < size) {
        ssize_t sent = send(fd, buffer + done, size - done, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR)
            continue;
        if (sent <= 0)
            return -1;
        done += (size_t)sent;
    }
    return 0;
}

static int read_exact(int fd, unsigned char *buffer, size_t size)
{
    size_t done = 0;

    while (done < size) {
        ssize_t received = recv(fd, buffer + done, size - done, 0);
        if (received < 0 && errno == EINTR)
            continue;
        if (received <= 0)
            return -1;
        done += (size_t)received;
    }
    return 0;
}

/* True once the peer closed its end; MSG_PEEK keeps any bytes in place. */
static int peer_eof(int fd)
{
    unsigned char byte;
    ssize_t peek;

    do {
        peek = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    } while (peek < 0 && errno == EINTR);
    return peek == 0;
}

static int wait_peer_eof(int fd)
{
    struct pollfd pending = {.fd = fd, .events = POLLIN, .revents = 0};
    int round;

    for (round = 0; round < WAIT_SECONDS * 100; ++round) {
        if (peer_eof(fd))
            return 1;
        if (poll(&pending, 1, 10) < 0 && errno != EINTR)
            return 0;
    }
    return 0;
}

/* Reads one transferred direction off its socketpair end and checks the bytes. */
struct transfer_args {
    int read_fd;
    const unsigned char *pattern;
    unsigned char *received;
    int ok;
};

static void *transfer(void *argument)
{
    struct transfer_args *args = argument;

    args->ok = read_exact(args->read_fd, args->received, TRANSFER_BYTES) == 0 &&
               memcmp(args->received, args->pattern, TRANSFER_BYTES) == 0;
    return NULL;
}

static void case_a(void)
{
    int app_pair[2] = {-1, -1};
    struct uml_session_relay relay = {0};
    struct uml_session_relay_config config;
    struct transfer_args to_guest = {.read_fd = -1, .pattern = pattern_a,
        .received = received_a, .ok = 0};
    struct transfer_args to_app = {.read_fd = -1, .pattern = pattern_b,
        .received = received_b, .ok = 0};
    pthread_t readers[2];
    int guest, ok;

    fill_pattern(pattern_a, TRANSFER_BYTES, 20251122u);
    fill_pattern(pattern_b, TRANSFER_BYTES, 62112025u);
    if (make_pair(app_pair) != 0)
        goto broken;
    config.app_fd = app_pair[1];
    config.connect_fn = connect_fake;
    config.port = 4321;
    config.timeout_ms = 2345;
    atomic_store(&guest_end, -1);
    if (uml_session_relay_start(&relay, &config) != 0)
        goto started;
    if (write_all(app_pair[0], pattern_a, 1) != 0)
        goto started;
    guest = wait_guest_end();
    if (guest < 0)
        goto started;
    to_guest.read_fd = guest;
    to_app.read_fd = app_pair[0];
    /* Both readers run before the writes so neither socketpair buffer can
     * back up against the relay. */
    if (pthread_create(&readers[0], NULL, transfer, &to_guest) != 0 ||
        pthread_create(&readers[1], NULL, transfer, &to_app) != 0)
        goto broken;
    ok = guest >= 0 &&
         write_all(app_pair[0], pattern_a + 1, TRANSFER_BYTES - 1) == 0 &&
         write_all(guest, pattern_b, TRANSFER_BYTES) == 0 &&
         pthread_join(readers[0], NULL) == 0 && pthread_join(readers[1], NULL) == 0 &&
         to_guest.ok && to_app.ok &&
         atomic_load_explicit(&recorded_port, memory_order_relaxed) == 4321u &&
         atomic_load_explicit(&recorded_timeout, memory_order_relaxed) == 2345u;
    report("a 1 MiB relay both directions", ok);
    uml_session_relay_stop(&relay);
    close(app_pair[0]);
    close(app_pair[1]);
    if (guest >= 0)
        close(guest);
    return;
started:
    report("a 1 MiB relay both directions", 0);
    uml_session_relay_stop(&relay);
    close(app_pair[0]);
    close(app_pair[1]);
    return;
broken:
    report("a 1 MiB relay both directions", 0);
    uml_session_relay_stop(&relay);
    close(app_pair[0]);
    close(app_pair[1]);
}

static void case_b(void)
{
    int app_pair[2] = {-1, -1};
    struct uml_session_relay relay = {0};
    struct uml_session_relay_config config;
    const unsigned char sent = 0x42;
    unsigned char received = 0;
    int guest, ok;

    if (make_pair(app_pair) != 0)
        goto broken;
    config.app_fd = app_pair[1];
    config.connect_fn = connect_refused;
    config.port = 5201;
    config.timeout_ms = 900;
    atomic_store(&guest_end, -1);
    atomic_store(&connection_attempts, 0);
    if (uml_session_relay_start(&relay, &config) != 0)
        goto broken;
    if (write_all(app_pair[0], &sent, 1) != 0)
        goto broken;
    guest = wait_guest_end();
    if (guest < 0)
        goto broken;
    apply_timeouts(guest);
    ok = read_exact(guest, &received, 1) == 0 && received == sent &&
         atomic_load(&connection_attempts) == 2 &&
         atomic_load_explicit(&recorded_port, memory_order_relaxed) == 5201u &&
         atomic_load_explicit(&recorded_timeout, memory_order_relaxed) == 900u;
    report("b retry delivers the queued first byte", ok);
    uml_session_relay_stop(&relay);
    close(guest);
    close(app_pair[0]);
    close(app_pair[1]);
    return;
broken:
    report("b retry delivers the queued first byte", 0);
    uml_session_relay_stop(&relay);
    close(app_pair[0]);
    close(app_pair[1]);
}

static void case_c(void)
{
    int app_pair[2] = {-1, -1};
    struct uml_session_relay relay = {0};
    struct uml_session_relay_config config;
    const unsigned char first = 0x23;
    const unsigned char second = 0x91;
    unsigned char received = 0;
    int guest = -1;
    int ok;

    if (make_pair(app_pair) != 0)
        goto broken;
    config.app_fd = app_pair[1];
    config.connect_fn = connect_fake;
    config.port = 5201;
    config.timeout_ms = 100;
    atomic_store(&guest_end, -1);
    if (uml_session_relay_start(&relay, &config) != 0)
        goto broken;
    if (write_all(app_pair[0], &first, 1) != 0)
        goto broken;
    guest = wait_guest_end();
    if (guest < 0)
        goto broken;
    apply_timeouts(guest);
    if (read_exact(guest, &received, 1) != 0 || received != first)
        goto broken;
    if (shutdown(guest, SHUT_WR) != 0 || !wait_peer_eof(guest))
        goto broken;
    close(guest);
    guest = -1;
    atomic_store(&guest_end, -1);
    if (write_all(app_pair[0], &second, 1) != 0)
        goto broken;
    guest = wait_guest_end();
    if (guest < 0)
        goto broken;
    apply_timeouts(guest);
    ok = read_exact(guest, &received, 1) == 0 && received == second;
    uml_session_relay_stop(&relay);
    report("c app stream reconnects after guest close", ok && wait_peer_eof(app_pair[0]));
    close(guest);
    close(app_pair[0]);
    close(app_pair[1]);
    return;
broken:
    report("c app stream reconnects after guest close", 0);
    uml_session_relay_stop(&relay);
    if (guest >= 0)
        close(guest);
    close(app_pair[0]);
    close(app_pair[1]);
}

static int wait_to_connect(unsigned int port, unsigned int timeout_ms, int cancel_fd)
{
    atomic_store(&recorded_port, port);
    struct pollfd cancel = {.fd = cancel_fd, .events = POLLRDHUP};
    return poll(&cancel, 1, (int)timeout_ms) > 0 ? -ECANCELED : -ETIMEDOUT;
}

static void case_d(void)
{
    int app[2];
    if (make_pair(app) != 0) {
        report("d session stop cancels a pending connection", 0);
        return;
    }
    const struct uml_session_relay_config config = {
        .app_fd = app[1], .connect_fn = wait_to_connect, .port = 4321, .timeout_ms = 1500,
    };
    struct uml_session_relay relay = {0};
    struct timespec begin, end;
    const unsigned char first = 1;
    atomic_store(&recorded_port, 0);
    const int error = uml_session_relay_start(&relay, &config);
    int pending = 0;
    if (error == 0 && write_all(app[0], &first, 1) == 0) {
        const struct timespec pause = {.tv_sec = 0, .tv_nsec = 10 * 1000 * 1000};
        for (int round = 0; round < 50 && atomic_load(&recorded_port) == 0; ++round)
            nanosleep(&pause, NULL);
        pending = atomic_load(&recorded_port) == config.port;
    }
    clock_gettime(CLOCK_MONOTONIC, &begin);
    uml_session_relay_stop(&relay);
    clock_gettime(CLOCK_MONOTONIC, &end);
    const long elapsed = (end.tv_sec - begin.tv_sec) * 1000 + (end.tv_nsec - begin.tv_nsec) / 1000000;
    report("d session stop cancels a pending connection",
        pending && elapsed < 1000 && wait_peer_eof(app[0]));
    close(app[0]);
    close(app[1]);
}

int main(void)
{
    case_a();
    case_b();
    case_c();
    case_d();
    if (failures != 0) {
        printf("%d of %d relay check(s) failed\n", failures, checks);
        return 1;
    }
    printf("%d control relay checks passed\n", checks);
    return 0;
}
