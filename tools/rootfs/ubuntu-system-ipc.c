// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

union fd_control {
    struct cmsghdr align;
    unsigned char bytes[CMSG_SPACE(sizeof(int))];
};

static void fail(const char *operation)
{
    perror(operation);
    exit(EXIT_FAILURE);
}

static void send_fd(int socket, int fd)
{
    char byte = 'F';
    struct iovec frame = {&byte, sizeof(byte)};
    union fd_control control = {0};
    struct msghdr message = {
        .msg_iov = &frame, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes),
    };
    struct cmsghdr *item = CMSG_FIRSTHDR(&message);
    item->cmsg_level = SOL_SOCKET;
    item->cmsg_type = SCM_RIGHTS;
    item->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(item), &fd, sizeof(fd));
    if (sendmsg(socket, &message, MSG_NOSIGNAL) != sizeof(byte))
        fail("sendmsg SCM_RIGHTS");
}

static int receive_fd(int socket)
{
    char byte;
    struct iovec frame = {&byte, sizeof(byte)};
    union fd_control control = {0};
    struct msghdr message = {
        .msg_iov = &frame, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes),
    };
    if (recvmsg(socket, &message, MSG_CMSG_CLOEXEC) != sizeof(byte))
        fail("recvmsg SCM_RIGHTS");
    const struct cmsghdr *item = CMSG_FIRSTHDR(&message);
    if (byte != 'F' || (message.msg_flags & MSG_CTRUNC) || !item ||
        item->cmsg_level != SOL_SOCKET || item->cmsg_type != SCM_RIGHTS ||
        item->cmsg_len != CMSG_LEN(sizeof(int)))
        exit(EXIT_FAILURE);
    int fd;
    memcpy(&fd, CMSG_DATA(item), sizeof(fd));
    return fd;
}

static char *map_shared(int fd)
{
    char *memory = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (memory == MAP_FAILED)
        fail("mmap shared memfd");
    return memory;
}

int main(void)
{
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) < 0)
        fail("AF_UNIX socketpair");
    const pid_t child = fork();
    if (child < 0)
        fail("fork");
    if (child == 0) {
        close(sockets[0]);
        const int fd = receive_fd(sockets[1]);
        char *memory = map_shared(fd);
        if (strcmp(memory, "parent") != 0)
            return EXIT_FAILURE;
        memcpy(memory, "child", sizeof("child"));
        return EXIT_SUCCESS;
    }

    close(sockets[1]);
    const int fd = memfd_create("uml-ipc-check", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, 4096) < 0)
        fail("create memfd");
    char *memory = map_shared(fd);
    memcpy(memory, "parent", sizeof("parent"));
    send_fd(sockets[0], fd);
    close(sockets[0]);
    int status;
    if (waitpid(child, &status, 0) != child)
        fail("waitpid");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || strcmp(memory, "child") != 0)
        return EXIT_FAILURE;
    puts("UML_SYSTEM_IPC=pass");
    return EXIT_SUCCESS;
}
