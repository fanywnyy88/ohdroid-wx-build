/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static bool child_exit(pid_t pid, int expected)
{
    int status;
    return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == expected;
}

static bool process_pipe(void)
{
    int channel[2];
    if (pipe(channel))
        return false;
    pid_t child = fork();
    if (!child) {
        close(channel[0]);
        if (dup2(channel[1], STDOUT_FILENO) == STDOUT_FILENO) {
            close(channel[1]);
            execl("/bin/sh", "sh", "-c", "printf 'arm64'; exit 37", (char *)NULL);
        }
        _exit(1);
    }
    close(channel[1]);
    char output[6] = {0};
    ssize_t count = read(channel[0], output, sizeof(output));
    close(channel[0]);
    return child_exit(child, 37) && count == 5 && !memcmp(output, "arm64", 5);
}

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static _Thread_local int local;
static unsigned stage;

static void *thread_main(void *ignored)
{
    (void)ignored;
    local = 31;
    pthread_mutex_lock(&mutex);
    stage = 1;
    pthread_cond_signal(&ready);
    while (stage == 1)
        pthread_cond_wait(&ready, &mutex);
    pthread_mutex_unlock(&mutex);
    return local == 31 ? NULL : &stage;
}

static bool threads(void)
{
    pthread_t thread;
    local = 19;
    if (pthread_create(&thread, NULL, thread_main, NULL))
        return false;
    pthread_mutex_lock(&mutex);
    while (!stage)
        pthread_cond_wait(&ready, &mutex);
    stage = 2;
    pthread_cond_signal(&ready);
    pthread_mutex_unlock(&mutex);
    void *result;
    return pthread_join(thread, &result) == 0 && !result && local == 19;
}

static volatile sig_atomic_t last_signal;

static void got_signal(int signal)
{
    last_signal = signal;
}

static bool signals(void)
{
    struct sigaction action = {.sa_handler = got_signal};
    sigemptyset(&action.sa_mask);
    return sigaction(SIGUSR1, &action, NULL) == 0 && kill(getpid(), SIGUSR1) == 0 && last_signal == SIGUSR1;
}

static bool mapped_pages(void)
{
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0)
        return false;
    char *area = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (area == MAP_FAILED)
        return false;
    area[0] = 'P';
    const pid_t pid = fork();
    if (!pid) {
        area[0] = 'C';
        _exit(area[0] == 'C' ? 0 : 1);
    }
    const bool ok = child_exit(pid, 0) && mprotect(area, page, PROT_READ) == 0 && area[0] == 'P';
    return munmap(area, page) == 0 && ok;
}

static bool pty(void)
{
    const int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0)
        return false;
    char name[100];
    bool ok = false;
    if (grantpt(master) == 0 && unlockpt(master) == 0 && ptsname_r(master, name, sizeof(name)) == 0) {
        const pid_t pid = fork();
        if (!pid) {
            if (setsid() < 0)
                _exit(1);
            const int slave = open(name, O_RDWR | O_NOCTTY);
            if (slave < 0 || ioctl(slave, TIOCSCTTY, 0) || tcsetpgrp(slave, getpgrp()) ||
                tcgetpgrp(slave) != getpgrp())
                _exit(2);
            struct sigaction action = {.sa_handler = got_signal};
            sigemptyset(&action.sa_mask);
            struct winsize window = {.ws_row = 36, .ws_col = 91};
            if (sigaction(SIGWINCH, &action, NULL) || ioctl(slave, TIOCSWINSZ, &window))
                _exit(3);
            memset(&window, 0, sizeof(window));
            _exit(ioctl(slave, TIOCGWINSZ, &window) || window.ws_row != 36 || window.ws_col != 91 ||
                last_signal != SIGWINCH ? 4 : 0);
        }
        ok = child_exit(pid, 0);
    }
    close(master);
    return ok;
}

int main(void)
{
    static const struct { const char *name; bool (*run)(void); } tests[] = {
        {"process_pipe", process_pipe}, {"thread_tls", threads}, {"signal", signals},
        {"mmap_cow", mapped_pages}, {"pty_job_control", pty},
    };
    alarm(20);
    bool passed = true;
    for (size_t test = 0; test < sizeof(tests) / sizeof(tests[0]); ++test) {
        const bool ok = tests[test].run();
        printf("UML_COMPAT %s=%s\n", tests[test].name, ok ? "pass" : "fail");
        fflush(stdout);
        passed = passed && ok;
    }
    return passed ? 0 : 1;
}
