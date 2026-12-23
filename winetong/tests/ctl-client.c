/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Minimal WineTong control-protocol client for guest-side test programs.
 * It carries only the Unix transport and the Launch/TaskQuery frames those
 * programs need; the service itself is exercised on device. */

#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "ctl_io.h"
#include "wine_ctl.h"

static const char *g_unix_path;

static void apply_timeouts(int fd)
{
    struct timeval tv;

    tv.tv_sec = 5;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static int connect_unix(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    if (strlen(path) >= sizeof(addr.sun_path))
        return -1;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    apply_timeouts(fd);
    return fd;
}

static int open_conn(void)
{
    return connect_unix(g_unix_path);
}

static int send_frame(int fd, const struct winetong_ctl_header *header)
{
    uint8_t frame[WINETONG_CTL_HEADER_SIZE];

    if (winetong_ctl_encode_header(frame, header) != WINETONG_CTL_HEADER_SIZE)
        return -1;
    return ctl_write_exact(fd, frame, sizeof(frame));
}

static void fill_request(struct winetong_ctl_header *header, uint16_t opcode,
                         uint32_t request_id, uint32_t payload_length)
{
    memset(header, 0, sizeof(*header));
    header->magic = WINETONG_CTL_MAGIC;
    header->version = WINETONG_CTL_ABI_VERSION;
    header->opcode = opcode;
    header->request_id = request_id;
    header->status = WINETONG_CTL_STATUS_OK;
    header->payload_length = payload_length;
}

/* Reads one reply frame and its payload. */
static int recv_reply(int fd, struct winetong_ctl_header *reply,
                      uint8_t *payload, size_t payload_cap)
{
    uint8_t frame[WINETONG_CTL_HEADER_SIZE];

    if (ctl_read_exact(fd, frame, sizeof(frame)) != 0)
        return -1;
    if (winetong_ctl_decode_header(reply, frame) != 0)
        return -1;
    if (reply->payload_length > payload_cap)
        return -1;
    if (reply->payload_length > 0 &&
        ctl_read_exact(fd, payload, reply->payload_length) != 0)
        return -1;
    return 0;
}

/* Sends one Launch frame. argv is a NULL-terminated argument list. When pid
 * is not NULL it receives the guest pid from an OK reply payload (0 when the
 * instance already exited or the reply carried no payload); the caller
 * checks reply->status and reply->payload_length itself. */
static int do_launch_options(int fd, uint32_t request_id, uint16_t drive, const char *path,
                             const char *const *argv, const char *workdir, uint16_t options,
                             struct winetong_ctl_header *reply, int32_t *pid)
{
    struct winetong_ctl_header req;
    uint8_t payload[512];
    size_t argc = 0, used = WINETONG_CTL_LAUNCH_FIXED_SIZE;
    size_t path_length = strlen(path);
    size_t workdir_length = strlen(workdir);
    size_t i;

    while (argv != NULL && argv[argc] != NULL)
        argc++;
    used += path_length + workdir_length;
    for (i = 0; i < argc; i++)
        used += strlen(argv[i]) + 1;
    if (used > sizeof(payload))
        return -1;

    winetong_ctl_put_le16(payload + 0, drive);
    winetong_ctl_put_le16(payload + 2, options);
    winetong_ctl_put_le32(payload + 4, (uint32_t)path_length);
    winetong_ctl_put_le32(payload + 8, (uint32_t)argc);
    winetong_ctl_put_le32(payload + 12, (uint32_t)workdir_length);
    memcpy(payload + WINETONG_CTL_LAUNCH_FIXED_SIZE, path, path_length);
    used = WINETONG_CTL_LAUNCH_FIXED_SIZE + path_length;
    for (i = 0; i < argc; i++) {
        size_t length = strlen(argv[i]);
        memcpy(payload + used, argv[i], length);
        payload[used + length] = '\0';
        used += length + 1;
    }
    memcpy(payload + used, workdir, workdir_length);
    used += workdir_length;

    fill_request(&req, WINETONG_CTL_LAUNCH, request_id, (uint32_t)used);
    if (send_frame(fd, &req) != 0)
        return -1;
    if (ctl_write_exact(fd, payload, used) != 0)
        return -1;
    if (recv_reply(fd, reply, payload, sizeof(payload)) != 0)
        return -1;
    if (reply->opcode != WINETONG_CTL_LAUNCH || reply->request_id != request_id)
        return -1;
    if (pid != NULL) {
        if (reply->status == WINETONG_CTL_STATUS_OK &&
            reply->payload_length >= 4) {
            uint32_t raw = winetong_ctl_get_le32(payload + 0);

            /* The pid travels as int32; wrap the sign bit back. */
            *pid = raw > 0x7fffffffu ? (int32_t)(raw - 0x100000000u) : (int32_t)raw;
        } else {
            *pid = 0;
        }
    }
    return 0;
}

static int do_task_query(int fd, uint32_t request_id, uint8_t *state, int32_t *exit_code)
{
    struct winetong_ctl_header req, reply;
    uint8_t payload[64];

    fill_request(&req, WINETONG_CTL_TASK_QUERY, request_id, 0);
    if (send_frame(fd, &req) != 0)
        return -1;
    if (recv_reply(fd, &reply, payload, sizeof(payload)) != 0)
        return -1;
    if (reply.status != WINETONG_CTL_STATUS_OK || reply.opcode != WINETONG_CTL_TASK_QUERY ||
        reply.payload_length != WINETONG_CTL_TASK_SIZE)
        return -1;
    *state = payload[0];
    *exit_code = (int32_t)winetong_ctl_get_le32(payload + 4);
    return 0;
}

/* Polls one task record until it leaves the given state, one second at a
 * time, for at most attempts seconds. Returns 0 and fills state/exit_code
 * with the last observation. */
static int poll_task(uint32_t request_id, uint8_t from_state, int attempts,
                     uint8_t *state, int32_t *exit_code)
{
    int i;

    for (i = 0; i < attempts; i++) {
        int fd = open_conn();

        if (fd < 0)
            return -1;
        if (do_task_query(fd, request_id, state, exit_code) != 0) {
            close(fd);
            return -1;
        }
        close(fd);
        if (*state != from_state)
            return 0;
        sleep(1);
    }
    return 0;
}
