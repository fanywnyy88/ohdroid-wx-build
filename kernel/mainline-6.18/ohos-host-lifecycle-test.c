/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <os.h>

static unsigned int pread_calls;

ssize_t __real_pread(int fd, void *buffer, size_t length, off_t offset);

ssize_t __wrap_pread(int fd, void *buffer, size_t length, off_t offset)
{
	if (++pread_calls == 1) {
		errno = EINTR;
		return -1;
	}
	return __real_pread(fd, buffer, length, offset);
}

static void check_file(void)
{
	char path[] = "/tmp/uml-ohos-file.XXXXXX";
	char buffer[8];
	struct uml_stat st;
	unsigned long long size;
	int seed = mkstemp(path);
	int fd;

	assert(seed >= 0);
	os_close_file(seed);
	fd = os_open_file(path, of_cloexec(of_rdwr(OPENFLAGS())), 0);
	assert(unlink(path) == 0);
	assert(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
	assert(os_file_size(path, &size) == -ENOENT);
	assert(os_write_file(fd, "abcde", 5) == 5);
	assert(os_stat_fd(fd, &st) == 0 && st.ust_size == 5);
	assert(os_seek_file(fd, ULLONG_MAX) == -EOVERFLOW);
	assert(os_pread_file(fd, buffer, sizeof(buffer), 2) == 3);
	assert(pread_calls == 2 && memcmp(buffer, "cde", 3) == 0);
	assert(lseek(fd, 0, SEEK_CUR) == 5);
	assert(os_pread_file(fd, buffer, sizeof(buffer), 5) == 0);
	os_close_file(fd);
	assert(os_read_file(fd, buffer, sizeof(buffer)) == -EBADF);
}

static void check_console(void)
{
	static char large_write[262144];
	char buffer[8];
	int pair[2];
	int send_size = 4096;
	int written;

	assert(os_pipe(pair, 1, 1) == 0);
	assert(fcntl(pair[0], F_GETFD) == FD_CLOEXEC);
	assert(fcntl(pair[1], F_GETFD) == FD_CLOEXEC);
	assert(os_set_fd_block(pair[1], 0) == 0);
	assert(os_error_is_would_block(os_read_file(pair[1], buffer, sizeof(buffer))));
	assert(os_write_file(pair[0], "uml", 3) == 3);
	assert(os_read_file(pair[1], buffer, sizeof(buffer)) == 3);
	assert(memcmp(buffer, "uml", 3) == 0);
	assert(os_shutdown_socket(pair[0], 0, 1) == 0);
	assert(os_read_file(pair[1], buffer, sizeof(buffer)) == 0);

	assert(setsockopt(pair[1], SOL_SOCKET, SO_SNDBUF, &send_size, sizeof(send_size)) == 0);
	written = os_write_file(pair[1], large_write, sizeof(large_write));
	assert(written > 0 && written < (int)sizeof(large_write));
	os_close_file(pair[0]);
	os_close_file(pair[1]);
}

static void check_descriptor_passing(void)
{
	int pair[2], descriptors[2], received = -1;
	char data;
	uint64_t value;
	int next;

	assert(os_pipe(pair, 0, 1) == 0);
	descriptors[0] = os_eventfd(17, 0);
	assert(descriptors[0] >= 0);
	descriptors[1] = descriptors[0];
	assert(os_sendmsg_fds(pair[0], "1", 1, descriptors, 1) == 1);
	assert(os_rcv_fd_msg(pair[1], &received, 1, &data, 1) == 1 && data == '1');
	assert(received >= 0 && fcntl(received, F_GETFD) == FD_CLOEXEC);
	assert(os_read_file(received, &value, sizeof(value)) == sizeof(value) && value == 17);
	os_close_file(received);

	next = os_dup_file(descriptors[0]);
	assert(next >= 0);
	os_close_file(next);
	received = -1;
	assert(os_sendmsg_fds(pair[0], "2", 1, descriptors, 2) == 1);
	assert(os_rcv_fd_msg(pair[1], &received, 1, &data, 1) == -EMSGSIZE && received == -1);
	assert(os_dup_file(descriptors[0]) == next);
	os_close_file(next);
	os_close_file(descriptors[0]);
	os_close_file(pair[0]);
	os_close_file(pair[1]);
}

static int stage;
int uml_exitcode;

int uml_test_entry(int argc, char **argv, char **envp);

int linux_main(int argc, char **argv, char **envp)
{
	struct sigaction disposition;
	sigset_t mask;

	assert(stage++ == 0 && argc == 1 && argv[0] && !envp[0]);
	assert(sigaction(SIGPIPE, NULL, &disposition) == 0 && disposition.sa_handler == SIG_DFL);
	assert(pthread_sigmask(SIG_SETMASK, NULL, &mask) == 0 && sigismember(&mask, SIGPIPE) == 1);
	assert(raise(SIGPIPE) == 0);
	uml_exitcode = 17;
	return 0;
}

int uml_ohos_join_carrier(void)
{
	assert(stage++ == 1);
	return 0;
}

void os_timer_disable(int cpu)
{
	assert(stage++ == 2 && cpu == 0);
}

int deactivate_all_fds(void)
{
	assert(stage++ == 3);
	return 0;
}

void os_warn(const char *format, ...)
{
	(void)format;
	assert(0 && "unexpected launch or shutdown error");
}

static void check_entry(void)
{
	struct sigaction action = { .sa_handler = SIG_DFL };
	struct sigaction before, after;
	char arg[] = "linux";
	char *args[] = { arg, NULL };
	char *envp[] = { NULL };

	assert(sigemptyset(&action.sa_mask) == 0);
	assert(sigaction(SIGPIPE, &action, &before) == 0);
	assert(uml_test_entry(1, args, envp) == 17 && stage == 4);
	assert(sigaction(SIGPIPE, NULL, &after) == 0 && after.sa_handler == SIG_DFL);
	assert(sigaction(SIGPIPE, &before, NULL) == 0);
}

int main(void)
{
	check_file();
	check_console();
	check_descriptor_passing();
	check_entry();
	puts("Verified OHOS UML file, console and host entry contracts with POSIX fixtures");
	return 0;
}
