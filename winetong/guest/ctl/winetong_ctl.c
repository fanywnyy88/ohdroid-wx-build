/* SPDX-License-Identifier: GPL-2.0-or-later */
/* realpath, setenv and the POSIX signal interfaces sit behind feature-test
 * macros; X/Open 700 covers them on both the musl guest build and glibc. */
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
/* WineTong guest control service. Listens on AF_VSOCK port 5201 by default
 * or on an AF_UNIX path with --listen-unix, and handles connections one at a
 * time. Carries Hello, GetState, Launch and TaskQuery from
 * winetong/guest/ctl/wine_ctl.h. Accepted launches are recorded in a
 * process-global ring of the last 64 requests and executed right away: the
 * service forks an independent "wine <target>" child process as the winetong
 * user it already runs as, moving the record 1 -> 2 -> 3 with the exit code
 * collected by the main-loop reaper, so the reply pid and the recorded exit
 * code both describe the target itself and never the desktop session (the
 * session explorer is owned by wine-session, not by this service). The
 * execution environment (XWayland DISPLAY, WINEPREFIX, HOME) is read at
 * execution time from the env file written by wine-session; the target joins
 * the running virtual desktop through the wineserver's global desktop state,
 * the way every WineHua target does. The targets and workdirs must stay
 * regular files and directories inside their drive root. */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
/* Needs the struct sockaddr definition from sys/socket.h. */
#include <linux/vm_sockets.h>

#include "ctl_io.h"
#include "wine_ctl.h"

/* Implementation version reported by Hello, distinct from the wire ABI.
 * 2 is the B-2a execution layer: targets run as independent wine children. */
#define WINETONG_CTL_SERVICE_VERSION 3
/* Media staging asserts this marker in the built binary (it survives -s), so
 * a wrapper that copies an older service cannot enter a product unnoticed. */
__attribute__((used, retain)) static const char winetong_ctl_abi_marker[] = WINETONG_CTL_ABI_MARKER;
#define WINETONG_CTL_STATE_PATH "/run/winetong/ctl-state"
/* Production env file; --env overrides it for guest test fixtures. */
#define WINETONG_CTL_ENV_PATH "/run/winetong/ctl.env"
/* Production roots; --root-c/--root-z override them for guest test fixtures. */
#define WINETONG_CTL_DRIVE_Z_ROOT "/mnt/winetong-downloads"
#define WINETONG_CTL_RING_SIZE 64
/* Bounds the resolved drive roots; PATH_MAX is not portable everywhere. */
#define WINETONG_CTL_ROOT_MAX 4096
/* Bounds one KEY=VALUE line of the env file. */
#define WINETONG_CTL_ENV_LINE_MAX 512
#define WINETONG_VENUS_ICD "/usr/local/libexec/winetong-venus.json"
#define WINETONG_DXVK_READY "/run/winetong/dxvk-ready"
#define WINETONG_DXVK_DLLS "d3d8,d3d9,d3d10core,d3d11,dxgi"

/* Accepted and finished requests, oldest entries overwritten first. The
 * service stays single-threaded and reaps only from the main loop, so no
 * locking is needed. */
struct winetong_ctl_record {
    uint32_t request_id;
    uint8_t state;
    uint8_t reserved[3];
    int32_t exit_code;
    /* Guest pid while the record is in the running state; 0 once reaped or
     * when the process never started. */
    int32_t pid;
};

static struct winetong_ctl_record request_ring[WINETONG_CTL_RING_SIZE];
static size_t request_ring_head;
static size_t request_ring_count;

/* Execution environment read from the env file at launch time. Kept as
 * globals so the fork child can reach them without extra plumbing; only the
 * single main thread writes them, before the fork. */
static char exec_display[WINETONG_CTL_ENV_LINE_MAX];
static char exec_wineprefix[WINETONG_CTL_ENV_LINE_MAX];
static char exec_home[WINETONG_CTL_ENV_LINE_MAX];
static char exec_xmodifiers[WINETONG_CTL_ENV_LINE_MAX];
static uint32_t exec_default_renderer;
static int exec_has_default_renderer;

#ifndef AF_VSOCK
#define AF_VSOCK 40
#endif
#ifndef VMADDR_CID_ANY
#define VMADDR_CID_ANY (-1U)
#endif

static void usage(void)
{
    fprintf(stderr, "usage: winetong_ctl [--listen-unix PATH] [--state PATH] "
                    "[--env PATH] [--wine PATH] [--root-c PATH] [--root-z PATH]\n");
    fprintf(stderr, "       winetong_ctl --wine-desktop ENV WINE_ARGS...\n");
}

/* Parses one "key=value" token. Returns 0 for a known key with a decimal
 * value, -1 for anything else. */
static int parse_state_token(char *token, struct winetong_ctl_state *state)
{
    char *value = strchr(token, '=');
    char *end;
    unsigned long parsed;

    if (value == NULL)
        return -1;
    *value++ = '\0';
    if (value[0] < '0' || value[0] > '9')
        return -1;
    parsed = strtoul(value, &end, 10);
    if (end == value || *end != '\0')
        return -1;

    if (strcmp(token, "weston") == 0) {
        if (parsed > 1ul)
            return -1;
        if (parsed != 0)
            state->flags |= WINETONG_CTL_FLAG_WESTON_READY;
    } else if (strcmp(token, "hostfs_c") == 0) {
        if (parsed > 1ul)
            return -1;
        if (parsed != 0)
            state->flags |= WINETONG_CTL_FLAG_HOSTFS_C;
    } else if (strcmp(token, "hostfs_z") == 0) {
        if (parsed > 1ul)
            return -1;
        if (parsed != 0)
            state->flags |= WINETONG_CTL_FLAG_HOSTFS_Z;
    } else if (strcmp(token, "wine_pid") == 0) {
        if (parsed > 0xfffffffful)
            return -1;
        state->wine_pid = (uint32_t)parsed;
    } else {
        return -1;
    }
    return 0;
}

/* Reads "weston=0|1 hostfs_c=0|1 hostfs_z=0|1 wine_pid=<n>". A missing file,
 * a read error or any malformed token yields an all-zero state; GetState
 * never reports an error for this. */
static void load_state(const char *path, struct winetong_ctl_state *state)
{
    char buf[512];
    struct winetong_ctl_state parsed;
    ssize_t total = 0;
    char *token;
    int ok = 1;
    int fd;

    memset(state, 0, sizeof(*state));
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    /* A file larger than this read window is silently truncated and its
     * trailing keys read as zero. Accepted: the file is guest-controlled
     * with a fixed ~50-byte "<key>=<n>" format. */
    while (total < (ssize_t)(sizeof(buf) - 1)) {
        ssize_t n = read(fd, buf + total, sizeof(buf) - 1 - (size_t)total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ok = 0;
            break;
        }
        if (n == 0)
            break;
        total += n;
    }
    close(fd);
    if (!ok)
        return;
    buf[total] = '\0';

    memset(&parsed, 0, sizeof(parsed));
    token = strtok(buf, " \t\r\n");
    while (token != NULL) {
        if (parse_state_token(token, &parsed) != 0) {
            memset(&parsed, 0, sizeof(parsed));
            break;
        }
        token = strtok(NULL, " \t\r\n");
    }
    *state = parsed;
}

/* Stores one KEY=VALUE line into out when name matches the line key. Returns
 * 1 when the key matched and the value fit, 0 for a different key, -1 for an
 * overlong value. */
static int store_env_value(const char *name, const char *key, size_t key_length,
                           const char *value, size_t value_length,
                           char *out, size_t out_size)
{
    if (strlen(name) != key_length || memcmp(name, key, key_length) != 0)
        return 0;
    if (value_length >= out_size)
        return -1;
    memcpy(out, value, value_length);
    out[value_length] = '\0';
    return 1;
}

/* Reads the execution environment written by wine-session into
 * /run/winetong/ctl.env (one KEY=VALUE line each: DISPLAY, WINEPREFIX,
 * HOME, D3D_RENDERER). This is deliberately separate from ctl-state: the state line
 * is a decimal flag/pid contract whose parser rejects unknown keys, while
 * these are strings consumed only here, so a future wine-session can add
 * keys without touching the state format. Unknown keys and values that do
 * not fit are ignored; a missing DISPLAY leaves exec_display empty and
 * execution reports BUSY. Returns 0 when the file was readable, -1
 * otherwise. */
static int load_exec_env(const char *path)
{
    static char buf[8192];
    ssize_t total = 0;
    size_t offset = 0;
    int fd;
    int ok = 1;

    exec_display[0] = '\0';
    exec_wineprefix[0] = '\0';
    exec_home[0] = '\0';
    exec_xmodifiers[0] = '\0';
    exec_default_renderer = 0;
    exec_has_default_renderer = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    while (total < (ssize_t)sizeof(buf) - 1) {
        ssize_t n = read(fd, buf + total, sizeof(buf) - 1 - (size_t)total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ok = 0;
            break;
        }
        if (n == 0)
            break;
        total += n;
    }
    close(fd);
    if (!ok)
        return -1;
    buf[total] = '\0';

    while (offset < (size_t)total) {
        const char *line = buf + offset;
        size_t line_length = strcspn(line, "\n");
        const char *equals = memchr(line, '=', line_length);
        size_t key_length, value_length;
        int stored;

        offset += line_length + 1;
        if (equals == NULL)
            continue;
        key_length = (size_t)(equals - line);
        value_length = line_length - key_length - 1;
        if (key_length == 0)
            continue;
        stored = store_env_value("DISPLAY", line, key_length, equals + 1,
                                 value_length, exec_display, sizeof(exec_display));
        if (stored == 0)
            stored = store_env_value("WINEPREFIX", line, key_length, equals + 1,
                                     value_length, exec_wineprefix,
                                     sizeof(exec_wineprefix));
        if (stored == 0)
            stored = store_env_value("HOME", line, key_length, equals + 1,
                                     value_length, exec_home, sizeof(exec_home));
        if (stored == 0)
            stored = store_env_value("XMODIFIERS", line, key_length, equals + 1,
                                     value_length, exec_xmodifiers, sizeof(exec_xmodifiers));
        if (stored == 0 && key_length == sizeof("D3D_RENDERER") - 1 &&
            memcmp(line, "D3D_RENDERER", key_length) == 0 && value_length == 1 &&
            equals[1] >= '0' && equals[1] <= (char)('0' + WINETONG_CTL_RENDERER_MASK)) {
            exec_default_renderer = (uint32_t)(equals[1] - '0');
            exec_has_default_renderer = 1;
        }
    }
    return 0;
}

/* Launch targets must be regular files inside their drive root (Task 9
 * review memo). A symlink is accepted only when its full resolution stays
 * inside the same root, which also covers symlinked path components;
 * directories and every other file type are rejected. Returns
 * WINETONG_CTL_STATUS_OK or WINETONG_CTL_STATUS_EINVAL. */
static uint32_t check_exec_target(const char *root, const char *guest_path)
{
    struct stat info;
    char root_real[WINETONG_CTL_ROOT_MAX];
    char target_real[WINETONG_CTL_ROOT_MAX];
    size_t root_length;

    if (lstat(guest_path, &info) != 0)
        return WINETONG_CTL_STATUS_EINVAL;
    if (!S_ISREG(info.st_mode) && !S_ISLNK(info.st_mode))
        return WINETONG_CTL_STATUS_EINVAL;
    if (realpath(root, root_real) == NULL ||
        realpath(guest_path, target_real) == NULL)
        return WINETONG_CTL_STATUS_EINVAL;
    root_length = strlen(root_real);
    if (strncmp(target_real, root_real, root_length) != 0 ||
        (target_real[root_length] != '\0' && target_real[root_length] != '/'))
        return WINETONG_CTL_STATUS_EINVAL;
    if (stat(target_real, &info) != 0 || !S_ISREG(info.st_mode))
        return WINETONG_CTL_STATUS_EINVAL;
    return WINETONG_CTL_STATUS_OK;
}

static void set_session_env(void)
{
    char dxvk_marker[WINETONG_CTL_ENV_LINE_MAX + 40];
    if (exec_display[0] != '\0') setenv("DISPLAY", exec_display, 1);
    if (exec_xmodifiers[0])
        setenv("XMODIFIERS", exec_xmodifiers, 1);
    if (exec_wineprefix[0] != '\0') setenv("WINEPREFIX", exec_wineprefix, 1);
    if (exec_home[0] != '\0') setenv("HOME", exec_home, 1);
    if (exec_wineprefix[0] != '\0' &&
        snprintf(dxvk_marker, sizeof(dxvk_marker), "%s/drive_c/windows/.winetong-dxvk", exec_wineprefix) > 0 &&
        access(dxvk_marker, F_OK) == 0)
        setenv("WINEDLLOVERRIDES", WINETONG_DXVK_DLLS "=b", 1);
}

static int dxvk_available(void)
{
    return access(WINETONG_DXVK_READY, R_OK) == 0 && access(WINETONG_VENUS_ICD, R_OK) == 0;
}

static uint32_t default_renderer(void)
{
    /* Older session scripts start the desktop with WineD3D. */
    if (!exec_has_default_renderer)
        return 0;
    if (exec_default_renderer == WINETONG_CTL_RENDERER_OPENGL ||
        exec_default_renderer == WINETONG_CTL_RENDERER_VULKAN)
        return exec_default_renderer;
    return dxvk_available() ? WINETONG_CTL_RENDERER_DXVK : 0;
}

static void set_renderer_env(uint32_t renderer)
{
    if (renderer == WINETONG_CTL_RENDERER_OPENGL) {
        setenv("WINE_D3D_CONFIG", "renderer=gl", 1);
    } else if (renderer == WINETONG_CTL_RENDERER_VULKAN) {
        setenv("WINE_D3D_CONFIG", "renderer=vulkan", 1);
        if (access(WINETONG_VENUS_ICD, R_OK) == 0)
            setenv("VK_DRIVER_FILES", WINETONG_VENUS_ICD, 1);
    } else if (renderer == WINETONG_CTL_RENDERER_DXVK) {
        setenv("WINEDLLOVERRIDES", WINETONG_DXVK_DLLS "=n", 1);
        setenv("VK_DRIVER_FILES", WINETONG_VENUS_ICD, 1);
        setenv("UML_VENUS_GRAPHICS_COMPAT", "1", 1);
        setenv("DXVK_LOG_PATH", "none", 1);
    }
}

#define WINETONG_CTL_PROCESS_PAGE_COUNT \
    ((WINETONG_CTL_MAX_PAYLOAD - WINETONG_CTL_PROCESS_CURSOR_SIZE) / \
     (WINETONG_CTL_PROCESS_FIXED_SIZE + WINETONG_CTL_PROCESS_NAME_MAX))
#define WINETONG_CTL_PROCESS_SCAN_MAX 1024
#define WINETONG_CTL_PROC_CMDLINE_MAX 8192
#define WINETONG_CTL_PROC_ENVIRON_MAX 65536

struct process_row {
    int32_t pid;
    uint64_t started;
    char name[WINETONG_CTL_PROCESS_NAME_MAX];
};

static const char *process_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *base = slash ? slash + 1 : path;
    if (backslash && backslash + 1 > base) base = backslash + 1;
    return base;
}

static int process_protected(const char *name)
{
    static const char *const names[] = {
        "explorer.exe", "desktop.exe", "keep-alive.exe", "services.exe", "rpcss.exe",
        "plugplay.exe", "winedevice.exe", "winemenubuilder.exe", "winlogon.exe",
        "csrss.exe", "wininit.exe", "lsass.exe", "svchost.exe", "conhost.exe", "start.exe",
        "desktop-probe-x86_64.exe", "desktop-probe-i686.exe"
    };
    size_t i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (!strcasecmp(name, names[i])) return 1;
    return 0;
}

/* Reads one /proc/<pid>/ file up to cap-1 bytes and NUL-terminates it. */
static ssize_t read_proc_file(pid_t pid, const char *file, char *buffer, size_t cap)
{
    char path[64];
    ssize_t total = 0;
    int fd;

    if (cap == 0) return -1;
    snprintf(path, sizeof(path), "/proc/%ld/%s", (long)pid, file);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    while ((size_t)total < cap - 1) {
        ssize_t count = read(fd, buffer + total, cap - 1 - (size_t)total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += count;
    }
    close(fd);
    buffer[total] = '\0';
    return total;
}

/* /proc/<pid>/environ is NUL-separated; the process must belong to the
 * session prefix, which also filters out unrelated host processes. */
static int process_in_prefix(pid_t pid)
{
    char *buffer;
    size_t prefix_length;
    char *entry;
    char *end;
    ssize_t length;

    if (exec_wineprefix[0] == '\0') return 0;
    prefix_length = strlen(exec_wineprefix);
    buffer = malloc(WINETONG_CTL_PROC_ENVIRON_MAX);
    if (buffer == NULL) return 0;
    length = read_proc_file(pid, "environ", buffer, WINETONG_CTL_PROC_ENVIRON_MAX);
    if (length <= 0) {
        free(buffer);
        return 0;
    }
    end = buffer + length;
    for (entry = buffer; entry < end; entry += strlen(entry) + 1) {
        if (strncmp(entry, "WINEPREFIX=", 11) == 0 &&
            strlen(entry + 11) == prefix_length &&
            memcmp(entry + 11, exec_wineprefix, prefix_length) == 0) {
            free(buffer);
            return 1;
        }
    }
    free(buffer);
    return 0;
}

/* Field 22 of /proc/<pid>/stat, i.e. the 20th token after the comm's closing
 * parenthesis. */
static int process_start_time(pid_t pid, uint64_t *started)
{
    char buffer[2048];
    char *close;
    char *token;
    int index;

    if (read_proc_file(pid, "stat", buffer, sizeof(buffer)) <= 0) return -1;
    close = strrchr(buffer, ')');
    if (close == NULL) return -1;
    token = close + 1;
    for (index = 0; index < 20; ++index) {
        while (*token == ' ') ++token;
        if (*token == '\0') return -1;
        if (index == 19) {
            char *end = NULL;
            unsigned long long value = strtoull(token, &end, 10);
            if (end == token) return -1;
            *started = value;
            return 0;
        }
        while (*token != '\0' && *token != ' ') ++token;
    }
    return -1;
}

/* Picks the Wine image path out of the process command line. Wine processes
 * carry the Windows image path as one argv element; infrastructure such as
 * wineserver has no .exe argument and is skipped. */
static int process_name(pid_t pid, char *name, size_t cap)
{
    char *buffer;
    char *arg;
    char *end;
    ssize_t length;
    int found = 0;

    buffer = malloc(WINETONG_CTL_PROC_CMDLINE_MAX);
    if (buffer == NULL) return 0;
    length = read_proc_file(pid, "cmdline", buffer, WINETONG_CTL_PROC_CMDLINE_MAX);
    if (length <= 0) {
        free(buffer);
        return 0;
    }
    end = buffer + length;
    for (arg = buffer; arg < end; arg += strlen(arg) + 1) {
        size_t arg_length = strlen(arg);
        if (arg_length < 4 || strcasecmp(arg + arg_length - 4, ".exe") != 0) continue;
        const char *base = process_basename(arg);
        if (strcasecmp(base, "winetong-task.exe") != 0) {
            snprintf(name, cap, "%s", base);
            found = 1;
            break;
        }
    }
    free(buffer);
    return found;
}

static int compare_process_rows(const void *left, const void *right)
{
    const struct process_row *a = left, *b = right;
    return a->pid < b->pid ? -1 : a->pid > b->pid ? 1 : 0;
}

static uint32_t list_processes(uint32_t after, uint8_t *reply, uint32_t *reply_length)
{
    struct process_row *rows;
    size_t found = 0;
    uint32_t used = WINETONG_CTL_PROCESS_CURSOR_SIZE;
    DIR *dir;
    struct dirent *entry;
    size_t i;

    rows = calloc(WINETONG_CTL_PROCESS_SCAN_MAX, sizeof(*rows));
    if (rows == NULL) return WINETONG_CTL_STATUS_BUSY;
    dir = opendir("/proc");
    if (dir == NULL) {
        free(rows);
        return WINETONG_CTL_STATUS_BUSY;
    }
    while ((entry = readdir(dir)) != NULL && found < WINETONG_CTL_PROCESS_SCAN_MAX) {
        char *end = NULL;
        long value = strtol(entry->d_name, &end, 10);
        pid_t pid;
        uint64_t started;

        if (value <= 0 || end == entry->d_name || *end != '\0') continue;
        pid = (pid_t)value;
        if ((uint32_t)pid <= after || pid == getpid()) continue;
        if (!process_in_prefix(pid)) continue;
        if (process_start_time(pid, &started) != 0) continue;
        if (!process_name(pid, rows[found].name, sizeof(rows[found].name))) continue;
        rows[found].pid = (int32_t)pid;
        rows[found].started = started;
        ++found;
    }
    closedir(dir);
    qsort(rows, found, sizeof(*rows), compare_process_rows);

    winetong_ctl_put_le32(reply, 0);
    if (found > WINETONG_CTL_PROCESS_PAGE_COUNT) {
        found = WINETONG_CTL_PROCESS_PAGE_COUNT;
        winetong_ctl_put_le32(reply, (uint32_t)rows[found - 1].pid);
    }
    for (i = 0; i < found; ++i) {
        size_t name_length = strlen(rows[i].name);
        uint32_t flags = process_protected(rows[i].name) ? WINETONG_CTL_PROCESS_PROTECTED : 0;

        if (name_length > WINETONG_CTL_PROCESS_NAME_MAX) continue;
        winetong_ctl_put_le32(reply + used, (uint32_t)rows[i].pid);
        winetong_ctl_put_le32(reply + used + 4, (uint32_t)rows[i].started);
        winetong_ctl_put_le32(reply + used + 8, (uint32_t)(rows[i].started >> 32));
        winetong_ctl_put_le16(reply + used + 12, (uint16_t)flags);
        winetong_ctl_put_le16(reply + used + 14, (uint16_t)name_length);
        memcpy(reply + used + WINETONG_CTL_PROCESS_FIXED_SIZE, rows[i].name, name_length);
        used += WINETONG_CTL_PROCESS_FIXED_SIZE + (uint32_t)name_length;
    }
    free(rows);
    *reply_length = used;
    return WINETONG_CTL_STATUS_OK;
}

static uint32_t end_process(uint32_t pid_value, uint32_t low, uint32_t high)
{
    pid_t pid = (pid_t)pid_value;
    uint64_t started;
    char name[WINETONG_CTL_PROCESS_NAME_MAX];

    if (pid <= 0 || pid == getpid()) return WINETONG_CTL_STATUS_EINVAL;
    if (!process_in_prefix(pid)) return WINETONG_CTL_STATUS_NOT_FOUND;
    if (process_start_time(pid, &started) != 0) return WINETONG_CTL_STATUS_NOT_FOUND;
    if ((uint32_t)started != low || (uint32_t)(started >> 32) != high)
        return WINETONG_CTL_STATUS_NOT_FOUND;
    if (!process_name(pid, name, sizeof(name)) || process_protected(name))
        return WINETONG_CTL_STATUS_EINVAL;
    if (kill(pid, SIGKILL) != 0)
        return errno == ESRCH ? WINETONG_CTL_STATUS_NOT_FOUND : WINETONG_CTL_STATUS_BUSY;
    return WINETONG_CTL_STATUS_OK;
}

/* Runs a Wine command with the session environment and a bounded wait. The
 * service uses this instead of a private PE helper for registry updates. */
static uint32_t run_wine_command(const char *wine_path, char *const argv[])
{
    struct timespec started, now;
    pid_t pid;
    int status;
    int null_fd;

    pid = fork();
    if (pid < 0) return WINETONG_CTL_STATUS_BUSY;
    if (pid == 0) {
        null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (null_fd >= 0) {
            dup2(null_fd, STDOUT_FILENO);
            dup2(null_fd, STDERR_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        set_session_env();
        execvp(wine_path, argv);
        _exit(WINETONG_CTL_STATUS_BUSY);
    }
    clock_gettime(CLOCK_MONOTONIC, &started);
    for (;;) {
        pid_t waited = waitpid(pid, &status, WNOHANG);
        long elapsed_ms;
        if (waited == pid) break;
        if (waited < 0 && errno == EINTR) continue;
        if (waited < 0) return WINETONG_CTL_STATUS_BUSY;
        clock_gettime(CLOCK_MONOTONIC, &now);
        elapsed_ms = (now.tv_sec - started.tv_sec) * 1000L +
            (now.tv_nsec - started.tv_nsec) / 1000000L;
        if (elapsed_ms > 10000) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return WINETONG_CTL_STATUS_BUSY;
        }
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 10000000};
        nanosleep(&pause, NULL);
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ?
        WINETONG_CTL_STATUS_OK : WINETONG_CTL_STATUS_BUSY;
}

static uint32_t configure_windows_version(const char *wine_path, char *windows_path, uint32_t version)
{
    static const char *const versions[] = {NULL, NULL, "winxp", "win7", "win81", "win10", "win11"};
    char key[WINETONG_CTL_ROOT_MAX];
    char *base = strrchr(windows_path, '\\');
    char *argv[12];
    int argn = 0;

    if (base) ++base; else base = windows_path;
    if (!*base || strlen(base) >= 128 || strpbrk(base, "\\/:")) return WINETONG_CTL_STATUS_EINVAL;
    if (version < 1 || version >= sizeof(versions) / sizeof(versions[0]))
        return WINETONG_CTL_STATUS_EINVAL;
    if (snprintf(key, sizeof(key), "HKCU\\Software\\Wine\\AppDefaults\\%s", base) <= 0)
        return WINETONG_CTL_STATUS_EINVAL;
    argv[argn++] = (char *)wine_path;
    argv[argn++] = "reg";
    if (version == 1) {
        argv[argn++] = "delete";
        argv[argn++] = key;
        argv[argn++] = "/v";
        argv[argn++] = "Version";
        argv[argn++] = "/f";
    } else {
        argv[argn++] = "add";
        argv[argn++] = key;
        argv[argn++] = "/v";
        argv[argn++] = "Version";
        argv[argn++] = "/t";
        argv[argn++] = "REG_SZ";
        argv[argn++] = "/d";
        argv[argn++] = (char *)versions[version];
        argv[argn++] = "/f";
    }
    argv[argn] = NULL;
    return run_wine_command(wine_path, argv);
}

static uint32_t process_request(uint16_t opcode, const uint8_t *payload, uint32_t size,
                                const char *wine_path, const char *env_path, uint8_t *out, uint32_t *out_size)
{
    struct timespec started, finished;
    uint32_t result;

    (void)wine_path;
    if (load_exec_env(env_path) != 0 || exec_display[0] == '\0')
        return WINETONG_CTL_STATUS_BUSY;
    clock_gettime(CLOCK_MONOTONIC, &started);
    if (opcode == WINETONG_CTL_PROCESS_LIST) {
        if (size != WINETONG_CTL_PROCESS_CURSOR_SIZE) return WINETONG_CTL_STATUS_EINVAL;
        result = list_processes(winetong_ctl_get_le32(payload), out, out_size);
    } else if (opcode == WINETONG_CTL_PROCESS_END) {
        if (size != WINETONG_CTL_PROCESS_ID_SIZE) return WINETONG_CTL_STATUS_EINVAL;
        result = end_process(winetong_ctl_get_le32(payload), winetong_ctl_get_le32(payload + 4),
            winetong_ctl_get_le32(payload + 8));
    } else {
        return WINETONG_CTL_STATUS_EINVAL;
    }
    clock_gettime(CLOCK_MONOTONIC, &finished);
    fprintf(stderr, "winetong_ctl: process op=%u status=%u elapsed_ms=%ld\n",
            opcode, result, (finished.tv_sec - started.tv_sec) * 1000L +
            (finished.tv_nsec - started.tv_nsec) / 1000000L);
    if (result != WINETONG_CTL_STATUS_OK || opcode == WINETONG_CTL_PROCESS_END) *out_size = 0;
    return result;
}

/* The workdir is the child's working directory: it must be a directory
 * inside the same drive root. Returns OK or EINVAL and fills resolved with
 * the unix path on success. */
static uint32_t check_exec_workdir(const char *root, const char *workdir,
                                   size_t length, char *resolved, size_t resolved_size)
{
    struct stat info;
    char root_real[WINETONG_CTL_ROOT_MAX];
    char workdir_real[WINETONG_CTL_ROOT_MAX];
    size_t root_length;
    int length_out;

    length_out = snprintf(resolved, resolved_size, "%s/%.*s", root,
                          (int)length, workdir);
    if (length_out < 0 || (size_t)length_out >= resolved_size)
        return WINETONG_CTL_STATUS_EINVAL;
    if (realpath(root, root_real) == NULL ||
        realpath(resolved, workdir_real) == NULL)
        return WINETONG_CTL_STATUS_EINVAL;
    root_length = strlen(root_real);
    if (strncmp(workdir_real, root_real, root_length) != 0 ||
        (workdir_real[root_length] != '\0' && workdir_real[root_length] != '/'))
        return WINETONG_CTL_STATUS_EINVAL;
    if (stat(workdir_real, &info) != 0 || !S_ISDIR(info.st_mode))
        return WINETONG_CTL_STATUS_EINVAL;
    /* The child chdirs to the resolved real path so it cannot land in a
     * symlinked location outside the root. */
    if (snprintf(resolved, resolved_size, "%s", workdir_real) < 0)
        return WINETONG_CTL_STATUS_EINVAL;
    return WINETONG_CTL_STATUS_OK;
}

static struct winetong_ctl_record *find_request(uint32_t request_id)
{
    size_t i;

    for (i = 0; i < request_ring_count; i++) {
        size_t slot = (request_ring_head + WINETONG_CTL_RING_SIZE - 1 - i) % WINETONG_CTL_RING_SIZE;
        if (request_ring[slot].request_id == request_id)
            return &request_ring[slot];
    }
    return NULL;
}

static struct winetong_ctl_record *add_request(uint32_t request_id)
{
    struct winetong_ctl_record *slot = &request_ring[request_ring_head];

    memset(slot, 0, sizeof(*slot));
    slot->request_id = request_id;
    slot->state = WINETONG_CTL_TASK_ACCEPTED;
    request_ring_head = (request_ring_head + 1) % WINETONG_CTL_RING_SIZE;
    if (request_ring_count < WINETONG_CTL_RING_SIZE)
        request_ring_count++;
    return slot;
}

/* Drops the record add_request just returned: the fork failed, so the
 * request_id never became an accepted instance and must stay reusable. The
 * service is single-threaded and nothing can have moved the ring between the
 * two calls, so the record is exactly the newest slot. Without this rollback
 * the consumed id would answer OK to every retry while no instance exists. */
static void drop_newest_request(void)
{
    request_ring_head = (request_ring_head + WINETONG_CTL_RING_SIZE - 1) % WINETONG_CTL_RING_SIZE;
    memset(&request_ring[request_ring_head], 0, sizeof(request_ring[0]));
    if (request_ring_count > 0)
        request_ring_count--;
}

/* Reaps finished launches from the main loop (never from signal context):
 * moves their records 2 -> 3 and records the exit code. Exit codes are
 * WEXITSTATUS for normal exits and 128+signal for killed targets, both
 * collected from the wine child that ran the target itself. Called at the
 * top of every protocol iteration and before a connection is accepted, so a
 * TaskQuery always observes the current record states. */
static void reap_finished_children(void)
{
    int saved_errno = errno;

    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        size_t i;

        if (pid < 0 && errno == EINTR)
            continue;
        if (pid <= 0)
            break;
        for (i = 0; i < request_ring_count; i++) {
            size_t slot = (request_ring_head + WINETONG_CTL_RING_SIZE - 1 - i) % WINETONG_CTL_RING_SIZE;
            struct winetong_ctl_record *record = &request_ring[slot];

            if (record->pid != pid)
                continue;
            if (WIFEXITED(status))
                record->exit_code = (int32_t)WEXITSTATUS(status);
            else if (WIFSIGNALED(status))
                record->exit_code = (int32_t)(128 + WTERMSIG(status));
            record->state = WINETONG_CTL_TASK_EXITED;
            record->pid = 0;
            break;
        }
    }
    errno = saved_errno;
}

/* Kept empty on purpose: with SIG_IGN the kernel would auto-reap children
 * and waitpid could no longer report their exit codes. */
static void note_child_exit(int signo)
{
    (void)signo;
}

/* Writes the little-endian TaskQuery reply payload for record, or the
 * unknown-request payload when record is NULL. */
static uint32_t encode_task(const struct winetong_ctl_record *record, uint8_t out[WINETONG_CTL_TASK_SIZE])
{
    uint8_t state = record != NULL ? record->state : (uint8_t)WINETONG_CTL_TASK_UNKNOWN;
    int32_t exit_code = record != NULL ? record->exit_code : 0;

    out[0] = state;
    out[1] = 0;
    out[2] = 0;
    out[3] = 0;
    winetong_ctl_put_le32(out + 4, (uint32_t)exit_code);
    return WINETONG_CTL_STATUS_OK;
}

/* Returns 1 when a whole path component of buf equals "..". Components are
 * separated by '/' or '\\' (the payload may carry Windows-style separators);
 * leading or trailing dots on a component are fine, so "a..b.exe" passes. */
static int contains_dotdot(const uint8_t *buf, size_t length)
{
    size_t start = 0;
    size_t i;

    for (i = 0; i <= length; i++) {
        if (i < length && buf[i] != '/' && buf[i] != '\\')
            continue;
        if (i - start == 2 && buf[start] == '.' && buf[start + 1] == '.')
            return 1;
        start = i + 1;
    }
    return 0;
}

/* Parses and validates one Launch payload and, when everything checks out,
 * executes the target as an independent wine child. Every field is
 * bounds-checked; nothing is trusted. Returns the reply status and, through
 * reply_pid, the guest pid the reply carries (meaningful only on OK):
 * OK records the request as accepted and spawns it, EINVAL covers malformed
 * payloads and type/symlink/workdir violations, NOT_FOUND a missing target,
 * BUSY an execution environment or fork that is not usable yet. A repeated
 * request_id after validation returns OK without spawning again, so a
 * duplicate cannot start a second instance of the target; its reply reports
 * the recorded pid while that instance runs and 0 once it was reaped. */
static uint32_t handle_launch(const uint8_t *payload, uint32_t payload_length,
                              uint32_t request_id, const char *root_c, const char *root_z,
                              const char *env_path, const char *wine_path,
                              int32_t *reply_pid)
{
    static const char drive_letters[2] = { 'C', 'Z' };
    char guest_path[WINETONG_CTL_ROOT_MAX + WINETONG_CTL_MAX_PAYLOAD];
    char windows_path[WINETONG_CTL_MAX_PAYLOAD + 8];
    char exec_workdir[WINETONG_CTL_ROOT_MAX];
    char **argv;
    const char *root;
    struct winetong_ctl_record *record;
    struct stat target;
    uint32_t drive, options, renderer, version, path_length, argc, workdir_length, cursor, args_begin, i;
    size_t used, walk, argn;
    pid_t child_pid;
    int length;

    *reply_pid = 0;

    if (payload_length < WINETONG_CTL_LAUNCH_FIXED_SIZE)
        return WINETONG_CTL_STATUS_EINVAL;
    drive = winetong_ctl_get_le16(payload + 0);
    options = winetong_ctl_get_le16(payload + 2);
    renderer = options & WINETONG_CTL_RENDERER_MASK;
    version = options >> WINETONG_CTL_WINDOWS_SHIFT;
    path_length = winetong_ctl_get_le32(payload + 4);
    argc = winetong_ctl_get_le32(payload + 8);
    workdir_length = winetong_ctl_get_le32(payload + 12);
    if ((options & 0xf8u) || version > WINETONG_CTL_WINDOWS_MAX)
        return WINETONG_CTL_STATUS_EINVAL;
    if ((options & WINETONG_CTL_OPEN_DIRECTORY) && (argc || workdir_length || renderer || version))
        return WINETONG_CTL_STATUS_EINVAL;

    if (drive != WINETONG_CTL_DRIVE_C && drive != WINETONG_CTL_DRIVE_Z)
        return WINETONG_CTL_STATUS_EINVAL;
    root = drive == WINETONG_CTL_DRIVE_C ? root_c : root_z;
    if (root == NULL)
        return WINETONG_CTL_STATUS_EINVAL;
    /* Every argument takes at least its NUL byte, and the workdir and path
     * take their lengths, so these caps cannot overflow the payload. */
    cursor = WINETONG_CTL_LAUNCH_FIXED_SIZE;
    if (path_length == 0 || path_length > payload_length - cursor)
        return WINETONG_CTL_STATUS_EINVAL;
    if (memchr(payload + cursor, '\0', path_length) != NULL)
        return WINETONG_CTL_STATUS_EINVAL;
    if (contains_dotdot(payload + cursor, path_length))
        return WINETONG_CTL_STATUS_EINVAL;
    cursor += path_length;
    if (argc > payload_length - cursor)
        return WINETONG_CTL_STATUS_EINVAL;
    for (i = 0; i < argc; i++) {
        const uint8_t *end = memchr(payload + cursor, '\0', payload_length - cursor);
        if (end == NULL)
            return WINETONG_CTL_STATUS_EINVAL;
        cursor += (uint32_t)(end - (payload + cursor)) + 1;
    }
    if (workdir_length != payload_length - cursor)
        return WINETONG_CTL_STATUS_EINVAL;

    length = snprintf(guest_path, sizeof(guest_path), "%s/%.*s", root,
                      (int)path_length, (const char *)(payload + WINETONG_CTL_LAUNCH_FIXED_SIZE));
    if (length < 0 || (size_t)length >= sizeof(guest_path))
        return WINETONG_CTL_STATUS_EINVAL;
    if (stat(guest_path, &target) != 0)
        return WINETONG_CTL_STATUS_NOT_FOUND;

    /* Execution-layer target rules: regular file inside the drive root,
     * symlinks only when their resolution stays inside the same root. */
    if (options & WINETONG_CTL_OPEN_DIRECTORY) {
        if (check_exec_workdir(root, (const char *)(payload + WINETONG_CTL_LAUNCH_FIXED_SIZE),
                               path_length, exec_workdir, sizeof(exec_workdir)) != WINETONG_CTL_STATUS_OK)
            return WINETONG_CTL_STATUS_EINVAL;
    } else if (check_exec_target(root, guest_path) != WINETONG_CTL_STATUS_OK)
        return WINETONG_CTL_STATUS_EINVAL;

    /* The execution layer owns the workdir content validation: reject
     * embedded NUL bytes and traversal, then require a directory inside the
     * drive root. */
    exec_workdir[0] = '\0';
    if (workdir_length != 0) {
        if (memchr(payload + cursor, '\0', workdir_length) != NULL)
            return WINETONG_CTL_STATUS_EINVAL;
        if (contains_dotdot(payload + cursor, workdir_length))
            return WINETONG_CTL_STATUS_EINVAL;
        if (check_exec_workdir(root, (const char *)(payload + cursor), workdir_length,
                               exec_workdir, sizeof(exec_workdir)) != WINETONG_CTL_STATUS_OK)
            return WINETONG_CTL_STATUS_EINVAL;
    }

    /* An idempotent accept: a repeated request_id returns OK without adding
     * a second record or spawning the target again. Kept order (documented
     * batch-2 decision, triage "request_id 校验顺序"): the payload validation
     * runs first, so a duplicate is only recognized while its payload still
     * validates, and a well-formed duplicate answers from the record below
     * with the recorded pid — the child fork only ever happens for a fresh
     * record, so no request_id can reach this fork twice. */
    record = find_request(request_id);
    if (record != NULL) {
        *reply_pid = record->pid;
        return WINETONG_CTL_STATUS_OK;
    }

    /* Execution needs the session environment wine-session wrote out; a
     * launch arriving before WINETONG_READY is BUSY, not lost. */
    if (load_exec_env(env_path) != 0 || exec_display[0] == '\0')
        return WINETONG_CTL_STATUS_BUSY;
    if (renderer == WINETONG_CTL_RENDERER_DXVK && !dxvk_available())
        return WINETONG_CTL_STATUS_UNSUPPORTED;
    if (renderer == 0)
        renderer = default_renderer();

    used = 0;
    windows_path[used++] = drive_letters[drive];
    windows_path[used++] = ':';
    windows_path[used++] = '\\';
    for (i = 0; i < path_length; i++) {
        char ch = (char)payload[WINETONG_CTL_LAUNCH_FIXED_SIZE + i];
        windows_path[used++] = ch == '/' ? '\\' : ch;
    }
    windows_path[used] = '\0';
    if (version != 0) {
        uint32_t status = configure_windows_version(wine_path, windows_path, version);
        if (status != WINETONG_CTL_STATUS_OK) return status;
    }

    /* The target runs as its own "wine <target>" process: no explorer
     * argument, no desktop option, so its pid stays the target's own. The
     * boot session writes HKCU\Software\Wine\Explorer\Desktop=shell, which
     * makes win32u open the running "shell" desktop instead of "Default";
     * the X11 driver then attaches the new window to the explorer's desktop
     * window through the shared desktop-window property. */
    argv = malloc((argc + 4) * sizeof(*argv));
    if (argv == NULL)
        return WINETONG_CTL_STATUS_BUSY;
    argn = 0;
    argv[argn++] = (char *)wine_path;
    if (options & WINETONG_CTL_OPEN_DIRECTORY) argv[argn++] = "explorer";
    argv[argn++] = windows_path;
    args_begin = WINETONG_CTL_LAUNCH_FIXED_SIZE + path_length;
    walk = args_begin;
    for (i = 0; i < argc; i++) {
        argv[argn++] = (char *)(payload + walk);
        walk += strlen((const char *)(payload + walk)) + 1;
    }
    argv[argn] = NULL;

    record = add_request(request_id);
    child_pid = fork();
    if (child_pid == 0) {
        /* Child: the service already runs as the winetong user with the
         * guest environment; the session-provided values take precedence. An
         * exec failure exits 127 so the parent records it as the target's
         * exit code. */
        if (exec_workdir[0] != '\0') {
            if (chdir(exec_workdir) != 0) _exit(126);
        } else {
            /* No explicit workdir: start in the target's own directory. The
             * cwd inherited from init is the Unix root, which Wine cannot map
             * to a drive and ShellExecute cannot restore; the target's parent
             * is inside the validated drive root, so Wine can open it and the
             * game sees its own files. */
            char target_dir[sizeof(guest_path)];
            char *slash;
            snprintf(target_dir, sizeof(target_dir), "%s", guest_path);
            slash = strrchr(target_dir, '/');
            if (slash == NULL) _exit(126);
            *slash = '\0';
            if (chdir(target_dir) != 0) _exit(126);
        }
        set_session_env();
        set_renderer_env(renderer);
        execvp(wine_path, argv);
        _exit(127);
    }
    if (child_pid < 0) {
        /* The spawn never happened, so the request_id stays unconsumed: the
         * record is dropped and the reply is BUSY, letting the client retry
         * the same id instead of pinning it to an instance that does not
         * exist. */
        drop_newest_request();
        free(argv);
        return WINETONG_CTL_STATUS_BUSY;
    }
    record->pid = (int32_t)child_pid;
    record->state = WINETONG_CTL_TASK_RUNNING;
    *reply_pid = record->pid;
    free(argv);
    return WINETONG_CTL_STATUS_OK;
}

static int send_reply(int fd, uint16_t opcode, uint32_t request_id, uint32_t status,
                      const uint8_t *payload, uint32_t payload_length)
{
    struct winetong_ctl_header header;
    uint8_t frame[WINETONG_CTL_HEADER_SIZE];

    memset(&header, 0, sizeof(header));
    header.magic = WINETONG_CTL_MAGIC;
    header.version = WINETONG_CTL_ABI_VERSION;
    header.opcode = opcode;
    header.request_id = request_id;
    header.status = status;
    header.payload_length = payload_length;
    if (winetong_ctl_encode_header(frame, &header) != WINETONG_CTL_HEADER_SIZE)
        return -1;
    if (ctl_write_exact(fd, frame, sizeof(frame)) != 0)
        return -1;
    if (payload_length != 0 && ctl_write_exact(fd, payload, payload_length) != 0)
        return -1;
    return 0;
}

static void handle_conn(int fd, const char *state_path, const char *root_c, const char *root_z,
                        const char *env_path, const char *wine_path)
{
    uint8_t request[WINETONG_CTL_HEADER_SIZE];
    uint8_t payload[WINETONG_CTL_MAX_PAYLOAD];
    uint8_t hello[WINETONG_CTL_HELLO_SIZE];
    uint8_t encoded_state[WINETONG_CTL_STATE_SIZE];
    uint8_t encoded_task[WINETONG_CTL_TASK_SIZE];
    uint8_t encoded_launch[WINETONG_CTL_LAUNCH_REPLY_SIZE];
    uint8_t processes[WINETONG_CTL_MAX_PAYLOAD];

    for (;;) {
        struct winetong_ctl_header header;
        uint16_t opcode;
        uint32_t request_id;
        uint32_t status;
        uint32_t payload_length = 0;
        const uint8_t *reply_payload = NULL;

        /* Collect exited launches first so TaskQuery and Launch see the
         * current record states even over a long-lived connection. */
        reap_finished_children();
        if (ctl_read_exact(fd, request, sizeof(request)) != 0)
            return;
        opcode = winetong_ctl_get_le16(request + 6);
        request_id = winetong_ctl_get_le32(request + 8);

        /* Bad magic or ABI version: one status=2 reply, then drop. */
        if (winetong_ctl_decode_header(&header, request) != 0) {
            send_reply(fd, opcode, request_id, WINETONG_CTL_STATUS_EINVAL, NULL, 0);
            return;
        }
        /* A declared payload over the cap gets the same rejection. */
        if (header.payload_length > WINETONG_CTL_MAX_PAYLOAD) {
            send_reply(fd, opcode, request_id, WINETONG_CTL_STATUS_EINVAL, NULL, 0);
            return;
        }
        if (header.payload_length != 0 &&
            ctl_read_exact(fd, payload, header.payload_length) != 0)
            return;

        if (header.opcode == WINETONG_CTL_HELLO) {
            winetong_ctl_put_le16(hello + 0, WINETONG_CTL_ABI_VERSION);
            winetong_ctl_put_le16(hello + 2, WINETONG_CTL_SERVICE_VERSION);
            status = WINETONG_CTL_STATUS_OK;
            reply_payload = hello;
            payload_length = sizeof(hello);
        } else if (header.opcode == WINETONG_CTL_GET_STATE) {
            struct winetong_ctl_state state;
            load_state(state_path, &state);
            winetong_ctl_put_le32(encoded_state + 0, state.flags);
            winetong_ctl_put_le32(encoded_state + 4, state.wine_pid);
            status = WINETONG_CTL_STATUS_OK;
            reply_payload = encoded_state;
            payload_length = sizeof(encoded_state);
        } else if (header.opcode == WINETONG_CTL_LAUNCH) {
            int32_t launch_pid = 0;

            status = handle_launch(payload, header.payload_length, header.request_id,
                                   root_c, root_z, env_path, wine_path, &launch_pid);
            if (status == WINETONG_CTL_STATUS_OK) {
                /* ABI v2: an OK Launch reply carries the guest pid of the
                 * target child (0 for a duplicate whose instance already
                 * exited); error replies keep an empty payload. */
                memset(encoded_launch, 0, sizeof(encoded_launch));
                winetong_ctl_put_le32(encoded_launch + 0, (uint32_t)launch_pid);
                reply_payload = encoded_launch;
                payload_length = sizeof(encoded_launch);
            }
        } else if (header.opcode == WINETONG_CTL_TASK_QUERY) {
            status = encode_task(find_request(header.request_id), encoded_task);
            reply_payload = encoded_task;
            payload_length = sizeof(encoded_task);
        } else if (header.opcode == WINETONG_CTL_PROCESS_LIST || header.opcode == WINETONG_CTL_PROCESS_END) {
            status = process_request(header.opcode, payload, header.payload_length, wine_path,
                                     env_path, processes, &payload_length);
            reply_payload = processes;
        } else {
            /* Unknown opcodes stay connected for forward compatibility. */
            status = WINETONG_CTL_STATUS_UNSUPPORTED;
        }

        if (send_reply(fd, header.opcode, header.request_id, status,
                       reply_payload, payload_length) != 0)
            return;
    }
}

static int vsock_listen(void)
{
    struct sockaddr_vm addr;
    int fd;

    fd = socket(AF_VSOCK, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "winetong_ctl: AF_VSOCK socket: %s\n", strerror(errno));
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_port = WINETONG_CTL_VSOCK_PORT;
    addr.svm_cid = VMADDR_CID_ANY;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 8) != 0) {
        fprintf(stderr, "winetong_ctl: vsock bind/listen: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int unix_listen(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    if (strlen(path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "winetong_ctl: unix path too long\n");
        return -1;
    }
    /* A stale socket from a previous run must not block bind. */
    unlink(path);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "winetong_ctl: AF_UNIX socket: %s\n", strerror(errno));
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 8) != 0) {
        fprintf(stderr, "winetong_ctl: unix bind/listen: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

/* Builds the production drive C root: $WINEPREFIX/drive_c, or the winetong
 * user's default prefix when WINEPREFIX is unset. Returns -1 when neither
 * variable is usable; Launch then reports status=2 for drive C. */
static int resolve_default_root_c(char *out, size_t size)
{
    const char *prefix = getenv("WINEPREFIX");
    const char *home = getenv("HOME");
    int length;

    if (prefix != NULL && prefix[0] != '\0')
        length = snprintf(out, size, "%s/drive_c", prefix);
    else if (home != NULL && home[0] != '\0')
        length = snprintf(out, size, "%s/.wine/drive_c", home);
    else
        return -1;
    if (length < 0 || (size_t)length >= size)
        return -1;
    return 0;
}

int main(int argc, char **argv)
{
    static char root_c_buffer[WINETONG_CTL_ROOT_MAX];
    const char *unix_path = NULL;
    const char *state_path = WINETONG_CTL_STATE_PATH;
    const char *env_path = WINETONG_CTL_ENV_PATH;
    /* Wine comes from PATH in production; --wine lets a guest test fixture
     * wrap or stand in for it. */
    const char *wine_path = "wine";
    const char *root_c = NULL;
    const char *root_z = WINETONG_CTL_DRIVE_Z_ROOT;
    struct sigaction action;
    int listen_fd;
    int i;

    if (argc == 2 && strcmp(argv[1], "--supports-desktop-renderer") == 0)
        return 0;
    if (argc >= 4 && strcmp(argv[1], "--wine-desktop") == 0) {
        if (load_exec_env(argv[2]) != 0 || exec_display[0] == '\0')
            return 1;
        const uint32_t renderer = default_renderer();
        set_session_env();
        set_renderer_env(renderer);
        printf("WINETONG_DEFAULT_RENDERER=%u\n", renderer);
        fflush(stdout);
        argv[2] = "wine";
        execvp(argv[2], &argv[2]);
        perror("winetong_ctl: wine");
        return 1;
    }

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--listen-unix") == 0 && i + 1 < argc) {
            unix_path = argv[++i];
        } else if (strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            state_path = argv[++i];
        } else if (strcmp(argv[i], "--env") == 0 && i + 1 < argc) {
            env_path = argv[++i];
        } else if (strcmp(argv[i], "--wine") == 0 && i + 1 < argc) {
            wine_path = argv[++i];
        } else if (strcmp(argv[i], "--root-c") == 0 && i + 1 < argc) {
            root_c = argv[++i];
        } else if (strcmp(argv[i], "--root-z") == 0 && i + 1 < argc) {
            root_z = argv[++i];
        } else {
            usage();
            return 2;
        }
    }
    if (root_c == NULL && resolve_default_root_c(root_c_buffer, sizeof(root_c_buffer)) == 0)
        root_c = root_c_buffer;

    signal(SIGPIPE, SIG_IGN);
    memset(&action, 0, sizeof(action));
    action.sa_handler = note_child_exit;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &action, NULL) != 0) {
        fprintf(stderr, "winetong_ctl: sigaction SIGCHLD: %s\n", strerror(errno));
        return 1;
    }
    listen_fd = unix_path != NULL ? unix_listen(unix_path) : vsock_listen();
    if (listen_fd < 0)
        return 1;
    /* Launched children exec a new program and must not keep either socket. */
    if (fcntl(listen_fd, F_SETFD, FD_CLOEXEC) != 0)
        fprintf(stderr, "winetong_ctl: listen FD_CLOEXEC: %s\n", strerror(errno));

    if (unix_path != NULL)
        printf("winetong_ctl: listening on unix %s, state %s, env %s\n", unix_path,
               state_path, env_path);
    else
        printf("winetong_ctl: listening on vsock port %u, state %s, env %s\n",
               (unsigned int)WINETONG_CTL_VSOCK_PORT, state_path, env_path);
    fflush(stdout);

    for (;;) {
        int fd;

        reap_finished_children();
        fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "winetong_ctl: accept: %s\n", strerror(errno));
            close(listen_fd);
            return 1;
        }
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0)
            fprintf(stderr, "winetong_ctl: FD_CLOEXEC: %s\n", strerror(errno));
        handle_conn(fd, state_path, root_c, root_z, env_path, wine_path);
        close(fd);
        reap_finished_children();
    }
}
