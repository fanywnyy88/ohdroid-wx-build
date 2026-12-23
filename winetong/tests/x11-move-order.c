// SPDX-License-Identifier: GPL-2.0-or-later
// Measure one X11 move before and after the other clients may process Expose.
// Arguments are XIDs in a dedicated Wine virtual desktop with two test windows.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xproto.h>
#include <X11/Xatom.h>
#include <X11/extensions/XRes.h>
#include <X11/extensions/record.h>
#include <stdint.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { left = 50, offset_y = 34, width = 160, height = 96 };
enum { first_ink = 0xe725a1, second_ink = 0x19bd47, witness = 0x643bec };
static Display *display, *record_display;
static Window desktop, rear, front;
static int shm_opcode, trial;
static XRecordContext context;
static pid_t owner[3];
static FILE *trace_marker;

static double milliseconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}

static XImage *read_region(int y)
{
    XImage *im = XGetImage(display, desktop, left, y + offset_y, width, height, AllPlanes, ZPixmap);
    if (!im) {
        fprintf(stderr, "MOVE_FAIL readback\n");
        exit(1);
    }
    return im;
}

struct counts {
    unsigned wrong, black, ink, sentinel;
};

static struct counts count_pixels(XImage *im, XImage *reference)
{
    struct counts result = {0};
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            unsigned long pixel = XGetPixel(im, x, y) & 0xffffff;
            result.wrong += pixel != (XGetPixel(reference, x, y) & 0xffffff);
            result.black += pixel == 0;
            result.ink += pixel == (((x / 13 + y / 11) % 2) ? first_ink : second_ink);
            result.sentinel += pixel == witness;
        }
    return result;
}

static void stamp(void)
{
    XGCValues values = {.subwindow_mode = IncludeInferiors};
    GC gc = XCreateGC(display, front, GCSubwindowMode, &values);
    for (int y = 0; y < height; y += 11)
        for (int x = 0; x < width; x += 13) {
            XSetForeground(display, gc, ((x / 13 + y / 11) % 2) ? first_ink : second_ink);
            XFillRectangle(display, front, gc, left - 40 + x, offset_y + y, width - x < 13 ? width - x : 13,
                           height - y < 11 ? height - y : 11);
        }
    XFreeGC(display, gc);
}

static const char *role(Window w)
{
    if (w == rear)
        return "rear";
    if (w == front)
        return "front";
    if (w == desktop)
        return "desktop";
    return NULL;
}

static uint32_t xid_at(const unsigned char *p)
{
    uint32_t id;
    memcpy(&id, p, sizeof(id));
    return id;
}

// Only metadata for the three named test windows is emitted. Never log image payloads.
static void record_event(XPointer closure, XRecordInterceptData *data)
{
    (void)closure;
    const unsigned char *p = data->data;
    if (!data->client_swapped && data->data_len >= 3) {
        int op = p[0];
        Window target = xid_at(p + 4);
        const char *name = NULL;
        if (data->category == XRecordFromClient) {
            if (op == X_CopyArea) {
                target = xid_at(p + 8);
                name = "CopyArea";
            } else if (op == X_PolyFillRectangle && target != front)
                name = "FillRect";
            else if (op == X_PutImage)
                name = "PutImage";
            else if (op == X_ConfigureWindow)
                name = "Configure";
            else if (op == shm_opcode && p[1] == 3)
                name = "ShmPutImage";
        } else if (data->category == XRecordFromServer && op == Expose)
            name = "Expose";
        if (name && role(target))
            printf("MOVE_WIRE i=%d t=%lu conn=%lx op=%s target=%s\n", trial, data->server_time, data->id_base,
                   name, role(target));
    }
    XRecordFreeData(data);
}

static pid_t wm_pid(Window window)
{
    Atom type;
    int format;
    unsigned long count, after;
    unsigned char *value = NULL;
    pid_t pid = -1;
    if (XGetWindowProperty(display, window, XInternAtom(display, "_NET_WM_PID", False), 0, 1, False,
                           XA_CARDINAL, &type, &format, &count, &after, &value) == Success &&
        type == XA_CARDINAL && format == 32 && count == 1)
        pid = (pid_t) * (unsigned long *)value;
    if (value)
        XFree(value);
    return pid;
}

static int start_record(void)
{
    int major, minor, event, error;
    if (!XRecordQueryVersion(display, &major, &minor))
        return 0;
    record_display = XOpenDisplay(NULL);
    if (!record_display)
        return 0;
    XQueryExtension(display, "MIT-SHM", &shm_opcode, &event, &error);
    XRecordRange *ranges[4] = {XRecordAllocRange(), XRecordAllocRange(), XRecordAllocRange(),
                               XRecordAllocRange()};
    if (!ranges[0] || !ranges[1] || !ranges[2] || !ranges[3])
        return 0;
    ranges[0]->core_requests.first = ranges[0]->core_requests.last = X_ConfigureWindow;
    ranges[0]->delivered_events.first = ranges[0]->delivered_events.last = Expose;
    ranges[1]->core_requests.first = ranges[1]->core_requests.last = X_CopyArea;
    ranges[2]->core_requests.first = ranges[2]->core_requests.last = X_PutImage;
    ranges[3]->core_requests.first = ranges[3]->core_requests.last = X_PolyFillRectangle;
    if (shm_opcode) {
        ranges[2]->ext_requests.ext_major.first = ranges[2]->ext_requests.ext_major.last = shm_opcode;
        ranges[2]->ext_requests.ext_minor.first = ranges[2]->ext_requests.ext_minor.last = 3;
    }
    // Each resource selects its owning X connection. Include the observer's move requests.
    XRecordClientSpec clients[64] = {desktop, rear, front,
                                     XGContextFromGC(DefaultGC(display, DefaultScreen(display)))};
    int nclients = 4;
    owner[0] = wm_pid(desktop);
    owner[1] = wm_pid(rear);
    owner[2] = wm_pid(front);
    XResClientIdSpec spec = {0, XRES_CLIENT_ID_PID_MASK};
    XResClientIdValue *ids = NULL;
    long nids = 0;
    XResQueryClientIds(display, 1, &spec, &nids, &ids);
    for (long i = 0; i < nids && nclients < 64; ++i) {
        pid_t pid = XResGetClientPid(&ids[i]);
        for (int j = 0; pid > 0 && j < 3; ++j) {
            if (pid == owner[j]) {
                clients[nclients++] = ids[i].spec.client;
                printf("MOVE_OWNER role=%s conn=%lx pid=%d\n",
                       j == 0   ? "desktop"
                       : j == 1 ? "rear"
                                : "front",
                       ids[i].spec.client, pid);
                break;
            }
        }
    }
    if (ids)
        XResClientIdsDestroy(nids, ids);
    int headers = trace_marker ? XRecordFromServerTime | XRecordFromClientTime : 0;
    context = XRecordCreateContext(display, headers, clients, nclients, ranges, 4);
    for (unsigned i = 0; i < 4; ++i)
        XFree(ranges[i]);
    XSync(display, False);
    return context && XRecordEnableContextAsync(record_display, context, record_event, NULL);
}

static int placed(Window w, int x, int y)
{
    XWindowAttributes a;
    return XGetWindowAttributes(display, w, &a) && a.map_state == IsViewable && a.x == x && a.y == y &&
           a.width == 385 && a.height == 160;
}

static int test_child(Window window, const char *expected)
{
    Window root, parent, *children = NULL;
    unsigned n;
    char *name = NULL;
    int valid = XQueryTree(display, window, &root, &parent, &children, &n) && parent == desktop &&
                XFetchName(display, window, &name) && name && !strcmp(name, expected);
    if (children)
        XFree(children);
    if (name)
        XFree(name);
    return valid;
}

// Temporarily defer only this test's repainting process. A watchdog resumes it
// on timeout or probe exit, independently of the X server and compositor.
static int defer_repair(pid_t pid, int rear_window, pid_t *watchdog)
{
    char path[64], command[4096] = {0};
    if (pid <= 1)
        return -1;
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    FILE *file = fopen(path, "rb");
    if (!file)
        return -1;
    size_t size = fread(command, 1, sizeof(command) - 1, file);
    fclose(file);
    if (!size || size == sizeof(command) - 1)
        return -1;
    // Wine may place an entire Windows command line in argv[0].
    for (size_t i = 0; i < size; ++i)
        if (!command[i])
            command[i] = ' ';
    if (rear_window ? !strstr(command, "desktop-probe-x86_64.exe") || strstr(command, "explorer.exe")
                    : !(strstr(command, "explorer.exe") && (strstr(command, "/desktop=WineTong,") ||
                                                            strstr(command, "/desktop=WineTongTrace,"))))
        return -1;
    int pipefd[2];
    if (pipe(pipefd))
        return -1;
    *watchdog = fork();
    if (*watchdog == 0) {
        close(pipefd[1]);
        struct pollfd p = {.fd = pipefd[0], .events = POLLIN};
        poll(&p, 1, 1500);
        kill(pid, SIGCONT);
        _exit(0);
    }
    close(pipefd[0]);
    if (*watchdog < 0 || kill(pid, SIGSTOP)) {
        close(pipefd[1]);
        if (*watchdog > 0)
            waitpid(*watchdog, NULL, 0);
        return -1;
    }
    snprintf(path, sizeof(path), "/proc/%d/status", pid);
    for (int n = 0; n < 50; ++n) {
        file = fopen(path, "r");
        if (!file)
            break;
        char line[128];
        int stopped = 0;
        while (fgets(line, sizeof(line), file))
            if (!strncmp(line, "State:", 6)) {
                stopped = strchr(line, 'T') != NULL;
                break;
            }
        fclose(file);
        if (stopped)
            return pipefd[1];
        usleep(1000);
    }
    close(pipefd[1]);
    waitpid(*watchdog, NULL, 0);
    return -1;
}

static int wire_move(int y)
{
    ++trial;
    XMoveWindow(display, rear, 40, 40);
    XMoveWindow(display, front, 40, y);
    XRaiseWindow(display, front);
    XSync(display, False);
    usleep(275000);
    if (!placed(front, 40, y))
        return 0;
    XRecordProcessReplies(record_display);
    printf("MOVE_NATURAL i=%d y=%d begin\n", trial, y);
    if (trace_marker) {
        fprintf(trace_marker, "WT_MOVE i=%d y=%d begin\n", trial, y);
        fflush(trace_marker);
    }
    XMoveWindow(display, front, 238, y);
    XFlush(display);
    // Leave clients and compositor alone throughout the repaint.
    usleep(235000);
    XSync(display, False);
    if (trace_marker) {
        fprintf(trace_marker, "WT_MOVE i=%d y=%d end\n", trial, y);
        fflush(trace_marker);
    }
    XRecordProcessReplies(record_display);
    printf("MOVE_NATURAL i=%d end\n", trial);
    return placed(front, 238, y);
}

static int run_move(int y, int gated, int marked, int tagged, int wire)
{
    ++trial;
    XMoveResizeWindow(display, rear, 40, 40, 385, 160);
    XMoveResizeWindow(display, front, 238, y, 385, 160);
    XRaiseWindow(display, front);
    XSync(display, False);
    usleep(400000);
    if (!placed(front, 238, y) || !placed(rear, 40, 40))
        return 0;
    XImage *reference = read_region(y);
    struct counts original = count_pixels(reference, reference);
    int flat = 1;
    for (int j = 0; j < height && flat; ++j)
        for (int i = 0; i < width && flat; ++i)
            flat = XGetPixel(reference, i, j) == XGetPixel(reference, 0, 0);
    if ((y == 240) != flat || original.ink || original.sentinel) {
        printf("MOVE_INVALID i=%d reference_flat=%d black=%u\n", trial, flat, original.black);
        XDestroyImage(reference);
        return 0;
    }
    XMoveWindow(display, front, 40, y);
    XSync(display, False);
    usleep(300000);
    if (!placed(front, 40, y)) {
        XDestroyImage(reference);
        return 0;
    }
    XSync(display, True);
    if (wire)
        XRecordProcessReplies(record_display);
    pid_t watchdog = 0;
    int gate_fd = -1;
    if (gated) {
        gate_fd = defer_repair(owner[y == 40 ? 1 : 0], y == 40, &watchdog);
        if (gate_fd < 0) {
            XDestroyImage(reference);
            return 0;
        }
    }
    if (marked)
        stamp();
    XImage *covered = read_region(y);
    struct counts before = count_pixels(covered, reference);
    XDestroyImage(covered);
    double start = milliseconds();
    XMoveWindow(display, front, 238, y);
    XImage *im = read_region(y);
    double captured = milliseconds();
    // Check the actual move before releasing the owner of the exposed window.
    int moved = placed(front, 238, y);
    if (gated) {
        close(gate_fd);
        waitpid(watchdog, NULL, 0);
    }
    XFlush(display);
    double release = milliseconds();
    struct counts now = count_pixels(im, reference);
    XDestroyImage(im);
    XEvent e;
    Window recipient = y == 40 ? rear : desktop;
    int exposed = 0, covers = 0;
    while (XCheckTypedWindowEvent(display, recipient, Expose, &e)) {
        int dx = y == 40 ? left - 40 : left;
        int dy = y == 40 ? offset_y : y + offset_y;
        ++exposed;
        covers |= e.xexpose.x <= dx && e.xexpose.y <= dy && e.xexpose.x + e.xexpose.width >= dx + width &&
                  e.xexpose.y + e.xexpose.height >= dy + height;
    }
    unsigned last = now.wrong;
    unsigned samples = 1;
    while (last && milliseconds() - release < 1500.) {
        im = read_region(y);
        last = count_pixels(im, reference).wrong;
        XDestroyImage(im);
        ++samples;
        if (last)
            usleep(1000);
    }
    double finish = milliseconds();
    if (wire) {
        XSync(display, False);
        usleep(20000);
        XRecordProcessReplies(record_display);
    }
    printf("MOVE_RESULT i=%d y=%d gate=%d mark=%d tag=%d moved=%d preInk=%u refBlack=%u "
           "wrong=%u black=%u ink=%u tagColor=%u expose=%d covers=%d readMs=%.2f "
           "settledMs=%.2f samples=%u last=%u\n",
           trial, y, gated, marked, tagged, moved, before.ink, original.black, now.wrong, now.black, now.ink,
           now.sentinel, exposed, covers, captured - start, finish - release, samples, last);
    XDestroyImage(reference);
    return moved && !last && (!marked || before.ink == width * height);
}

int main(int argc, char **argv)
{
    if (argc != 4 && argc != 5) {
        fprintf(stderr, "usage: x11-move-order DESKTOP_XID PE32PLUS_XID PE32_XID [TRACE_MARKER]\n");
        return 2;
    }
    if (argc == 5) {
        trace_marker = fopen(argv[4], "we");
        if (!trace_marker) {
            perror(argv[4]);
            return 2;
        }
    }
    desktop = strtoul(argv[1], NULL, 0);
    rear = strtoul(argv[2], NULL, 0);
    front = strtoul(argv[3], NULL, 0);
    display = XOpenDisplay(NULL);
    if (!desktop || !rear || !front || !display)
        return 2;
    if (!test_child(rear, "WineTong PE32+ desktop probe") ||
        !test_child(front, "WineTong PE32 desktop probe"))
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    XSelectInput(display, desktop, ExposureMask);
    XSelectInput(display, rear, ExposureMask);
    unsigned valid = 0;
    // Untagged, ungated trials show naturally observable intermediate pixels.
    if (!trace_marker) {
        for (int i = 0; i < 4; ++i) {
            valid += run_move(40, 0, 0, 0, 0);
            valid += run_move(240, 0, 0, 0, 0);
        }
    }
    int wire = start_record();
    printf("MOVE_RECORD available=%d\n", wire);
    if (!wire)
        return 1;
    for (int i = 0; i < 6; ++i) {
        valid += wire_move(40);
        valid += wire_move(240);
    }
    if (!trace_marker) {
        for (int i = 0; i < 2; ++i) {
            valid += run_move(40, 1, 1, 0, wire);
            valid += run_move(240, 1, 1, 0, wire);
        }
        // A server-side background fill can be identified by replacing its color.
        XSetWindowBackground(display, rear, witness);
        XSetWindowBackground(display, desktop, witness);
        valid += run_move(40, 1, 1, 1, wire);
        valid += run_move(240, 1, 1, 1, wire);
    } else {
        fclose(trace_marker);
    }
    if (wire) {
        XRecordDisableContext(display, context);
        XSync(display, False);
        XRecordProcessReplies(record_display);
        XRecordFreeContext(display, context);
    }
    if (record_display)
        XCloseDisplay(record_display);
    XCloseDisplay(display);
    printf("MOVE_DONE valid=%u total=%d\n", valid, trial);
    return valid == (unsigned)trial ? 0 : 1;
}
