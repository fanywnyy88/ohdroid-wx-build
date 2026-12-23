// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/android/binder.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "access_tokenid.h"

static const uint64_t server_token = 0x28001234;
static const uint64_t client_token = 0x28005678;
static const uint64_t first_token = 0x2800abcd;
static const uint32_t payload = 0x484f4e47;

static void require(bool condition, const char *operation)
{
    if (condition)
        return;
    fprintf(stderr, "HONGYUN_IPC_FAIL %s (errno=%d)\n", operation, errno);
    fflush(stderr);
    if (getpid() == 1)
        reboot(RB_POWER_OFF);
    exit(EXIT_FAILURE);
}

static uint64_t get_token(int fd, unsigned long command)
{
    uint64_t token = 0;
    require(ioctl(fd, command, &token) == 0, "read self or first-caller token");
    return token;
}

static void set_token(int fd, unsigned long command, uint64_t token)
{
    require(ioctl(fd, command, &token) == 0, "set self or first-caller token");
}

static void wait_child(pid_t pid)
{
    int status = 0;
    require(waitpid(pid, &status, 0) == pid, "wait for child");
    require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "child passed");
}

static void check_policy(int fd)
{
    set_token(fd, ACCESS_TOKENID_SET_TOKENID, server_token);
    set_token(fd, ACCESS_TOKENID_SET_FTOKENID, first_token);
    require(get_token(fd, ACCESS_TOKENID_GET_TOKENID) == server_token &&
        get_token(fd, ACCESS_TOKENID_GET_FTOKENID) == first_token, "root token round trip");

    ioctl_add_perm_data permissions = {.token = (uint32_t)client_token};
    ioctl_set_get_perm_data permission = {
        .token = permissions.token, .op_code = 37, .is_granted = true,
    };
    require(ioctl(fd, ACCESS_TOKENID_ADD_PERMISSIONS, &permissions) == 0, "register permission bitmap");
    require(ioctl(fd, ACCESS_TOKENID_SET_PERMISSION, &permission) == 0 &&
        ioctl(fd, ACCESS_TOKENID_GET_PERMISSION, &permission) == 1, "grant and read permission");

    pid_t child = fork();
    require(child >= 0, "fork policy test");
    if (child == 0) {
        require(get_token(fd, ACCESS_TOKENID_GET_TOKENID) == server_token &&
            get_token(fd, ACCESS_TOKENID_GET_FTOKENID) == 0, "fork inherits self and clears first caller");
        require(setgroups(0, NULL) == 0 && setgid(2000) == 0 && setuid(2000) == 0, "drop privileges");
        uint64_t candidate = client_token;
        require(ioctl(fd, ACCESS_TOKENID_SET_TOKENID, &candidate) == -1 && errno == EPERM,
            "unprivileged self-token change denied");
        require(ioctl(fd, ACCESS_TOKENID_SET_FTOKENID, &candidate) == -1 && errno == EPERM,
            "unprivileged first-caller change denied");
        require(ioctl(fd, ACCESS_TOKENID_SET_PERMISSION, &permission) == -1 && errno == EPERM,
            "unprivileged permission change denied");
        require(get_token(fd, ACCESS_TOKENID_GET_TOKENID) == server_token,
            "rejected operation preserves task identity");
        _exit(0);
    }
    wait_child(child);
    permission.is_granted = false;
    require(ioctl(fd, ACCESS_TOKENID_SET_PERMISSION, &permission) == 0 &&
        ioctl(fd, ACCESS_TOKENID_GET_PERMISSION, &permission) == 0, "revoke and read permission");
    require(ioctl(fd, ACCESS_TOKENID_REMOVE_PERMISSIONS, &permissions.token) == 0 &&
        ioctl(fd, ACCESS_TOKENID_GET_PERMISSION, &permission) == -1 && errno == ENODATA,
        "remove permission bitmap");
    puts("HONGYUN_TOKEN_POLICY=pass");
}

static int open_binder(void)
{
    int fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
    require(fd >= 0, "open Binder device");
    struct binder_version version;
    require(ioctl(fd, BINDER_VERSION, &version) == 0 &&
        version.protocol_version == BINDER_CURRENT_PROTOCOL_VERSION, "Binder protocol version");
    struct binder_feature_set features;
    require(ioctl(fd, BINDER_FEATURE_SET, &features) == 0 &&
        (features.feature_set & 5) == 5, "OpenHarmony token and sender feature bits");
    require(mmap(NULL, 1024 * 1024, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0) != MAP_FAILED,
        "map Binder buffer");
    return fd;
}

static void send_command(int fd, uint32_t command, const void *data, size_t size)
{
    unsigned char bytes[sizeof(command) + sizeof(struct binder_transaction_data)];
    require(size <= sizeof(bytes) - sizeof(command), "Binder command fits buffer");
    memcpy(bytes, &command, sizeof(command));
    if (size)
        memcpy(bytes + sizeof(command), data, size);
    struct binder_write_read request = {
        .write_size = sizeof(command) + size,
        .write_buffer = (uintptr_t)bytes,
    };
    require(ioctl(fd, BINDER_WRITE_READ, &request) == 0 &&
        request.write_consumed == request.write_size, "send Binder command");
}

static struct binder_transaction_data receive(int fd, uint32_t expected)
{
    for (;;) {
        unsigned char bytes[1024];
        struct binder_write_read request = {
            .read_size = sizeof(bytes), .read_buffer = (uintptr_t)bytes,
        };
        require(ioctl(fd, BINDER_WRITE_READ, &request) == 0, "receive Binder command");
        for (size_t offset = 0; offset < request.read_consumed;) {
            uint32_t command;
            require(request.read_consumed - offset >= sizeof(command), "Binder command header");
            memcpy(&command, bytes + offset, sizeof(command));
            offset += sizeof(command);
            size_t size = _IOC_SIZE(command);
            require(request.read_consumed - offset >= size, "Binder command payload");
            require(command != BR_FAILED_REPLY && command != BR_DEAD_REPLY && command != BR_ERROR,
                "Binder delivery accepted");
            if (command == expected) {
                struct binder_transaction_data transaction;
                memcpy(&transaction, bytes + offset, sizeof(transaction));
                return transaction;
            }
            if (command == BR_INCREFS || command == BR_ACQUIRE) {
                send_command(fd, command == BR_INCREFS ? BC_INCREFS_DONE : BC_ACQUIRE_DONE,
                    bytes + offset, size);
            }
            offset += size;
        }
    }
}

static void expect_sender(int fd, uint64_t token, uint64_t first, pid_t pid)
{
    struct access_token pair;
    struct binder_sender_info sender;
    require(ioctl(fd, BINDER_GET_ACCESS_TOKEN, &pair) == 0 &&
        pair.sender_tokenid == token && pair.first_tokenid == first, "transaction token and first caller");
    require(ioctl(fd, BINDER_GET_SENDER_INFO, &sender) == 0 &&
        sender.tokens.sender_tokenid == token && sender.tokens.first_tokenid == first &&
        sender.sender_pid_nr == (uint64_t)pid, "sender-info ioctl identity");
}

static void check_transactions(int token_fd)
{
    int server = open_binder();
    struct flat_binder_object manager = {.flags = FLAT_BINDER_FLAG_ACCEPTS_FDS};
    require(ioctl(server, BINDER_SET_CONTEXT_MGR_EXT, &manager) == 0, "register test context manager");
    send_command(server, BC_ENTER_LOOPER, NULL, 0);
    int completion[2];
    require(pipe(completion) == 0, "completion pipe");
    pid_t client = fork();
    require(client >= 0, "fork Binder client");
    if (client == 0) {
        close(completion[1]);
        close(server);
        set_token(token_fd, ACCESS_TOKENID_SET_TOKENID, client_token);
        set_token(token_fd, ACCESS_TOKENID_SET_FTOKENID, first_token);
        int fd = open_binder();
        struct binder_transaction_data request = {
            .code = 17, .data_size = sizeof(payload), .data.ptr.buffer = (uintptr_t)&payload,
        };
        send_command(fd, BC_TRANSACTION, &request, sizeof(request));
        struct binder_transaction_data reply = receive(fd, BR_REPLY);
        expect_sender(fd, server_token, first_token, 0);
        require(reply.data_size == sizeof(payload) &&
            *(const uint32_t *)(uintptr_t)reply.data.ptr.buffer == payload, "synchronous reply payload");
        send_command(fd, BC_FREE_BUFFER, &reply.data.ptr.buffer, sizeof(reply.data.ptr.buffer));

        int shared = memfd_create("hongyun-binder-fd", MFD_CLOEXEC);
        require(shared >= 0 && write(shared, &payload, sizeof(payload)) == sizeof(payload),
            "prepare Binder FD payload");
        struct binder_fd_object transfer = {
            .hdr.type = BINDER_TYPE_FD, .fd = (uint32_t)shared,
        };
        binder_size_t offset = 0;
        request = (struct binder_transaction_data){
            .code = 18, .flags = TF_ONE_WAY,
            .data_size = sizeof(transfer), .offsets_size = sizeof(offset),
            .data.ptr.buffer = (uintptr_t)&transfer, .data.ptr.offsets = (uintptr_t)&offset,
        };
        send_command(fd, BC_TRANSACTION, &request, sizeof(request));
        char ready;
        require(read(completion[0], &ready, 1) == 1 && ready == 'A', "one-way receipt confirmed");
        require(get_token(token_fd, ACCESS_TOKENID_GET_TOKENID) == client_token,
            "reply preserves client's self token");
        _exit(0);
    }
    close(completion[0]);
    struct binder_transaction_data incoming = receive(server, BR_TRANSACTION);
    require(incoming.code == 17 && incoming.sender_pid == client &&
        incoming.data_size == sizeof(payload) &&
        *(const uint32_t *)(uintptr_t)incoming.data.ptr.buffer == payload, "synchronous request payload");
    expect_sender(server, client_token, first_token, client);
    struct binder_transaction_data reply = {
        .data_size = sizeof(payload), .data.ptr.buffer = (uintptr_t)&payload,
    };
    send_command(server, BC_REPLY, &reply, sizeof(reply));
    send_command(server, BC_FREE_BUFFER, &incoming.data.ptr.buffer, sizeof(incoming.data.ptr.buffer));
    puts("HONGYUN_BINDER_SYNC=pass");

    incoming = receive(server, BR_TRANSACTION);
    require(incoming.code == 18 && incoming.sender_pid == 0 &&
        incoming.data_size == sizeof(struct binder_fd_object), "one-way request shape");
    expect_sender(server, client_token, first_token, client);
    struct binder_fd_object transfer;
    memcpy(&transfer, (const void *)(uintptr_t)incoming.data.ptr.buffer, sizeof(transfer));
    uint32_t value = 0;
    require(transfer.hdr.type == BINDER_TYPE_FD &&
        pread((int)transfer.fd, &value, sizeof(value), 0) == sizeof(value) &&
        value == payload, "received live Binder FD");
    close((int)transfer.fd);
    send_command(server, BC_FREE_BUFFER, &incoming.data.ptr.buffer, sizeof(incoming.data.ptr.buffer));
    require(write(completion[1], "A", 1) == 1, "acknowledge one-way receipt");
    close(completion[1]);
    wait_child(client);
    require(get_token(token_fd, ACCESS_TOKENID_GET_TOKENID) == server_token,
        "incoming identity does not replace server's self token");
    close(server);
    puts("HONGYUN_BINDER_ONEWAY_FD=pass");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    alarm(30);
    if (getpid() == 1) {
        require(mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) == 0, "mount devtmpfs");
    }
    int fd = open("/dev/access_token_id", O_RDWR | O_CLOEXEC);
    require(fd >= 0, "open AccessToken device");
    check_policy(fd);
    check_transactions(fd);
    close(fd);
    puts("HONGYUN_ACCESS_TOKEN_PROBE=pass");
    if (getpid() == 1)
        reboot(RB_POWER_OFF);
    return 0;
}
