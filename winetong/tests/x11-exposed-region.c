// SPDX-License-Identifier: GPL-2.0-or-later
// Compare the newly exposed pixels behind the PE32 probe with an unobscured reference.
// Run in the dedicated 640x480 WineTong test session with both Saved probes visible.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xcomposite.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static Display *display;
static int errors;

static int error(Display *connection, XErrorEvent *event)
{
    (void)connection;
    fprintf(stderr, "X error %u in request %u\n", event->error_code, event->request_code);
    errors++;
    return 0;
}

static Window find_window(Window parent, const char *name, int depth)
{
    Window root, up, *children = 0, match = 0;
    unsigned count = 0;
    if (!XQueryTree(display, parent, &root, &up, &children, &count))
        return 0;
    for (unsigned i = 0; i < count && !match; i++) {
        char *title = 0;
        if (XFetchName(display, children[i], &title) && title && !strcasecmp(title, name))
            match = children[i];
        if (title)
            XFree(title);
        if (!match && depth > 1)
            match = find_window(children[i], name, depth - 1);
    }
    if (children)
        XFree(children);
    return match;
}

static void delay_ms(unsigned count)
{
    usleep(count * 1000);
}

static int probe_geometry(Window w, int *x, int *y)
{
    Window root;
    unsigned width, height, border, depth;
    return XGetGeometry(display, w, &root, x, y, &width, &height, &border, &depth) && width == 385 &&
           height == 160;
}

static int measure(Window desktop, Window rear, Window front, int y, int trial)
{
    int x = 0, py = 0, rx = 0, ry = 0, ax, ay, fx = 0, fy = 0;
    const int initial_errors = errors;
    Window child, root = DefaultRootWindow(display);
    // Sample the reference with the front window entirely to the right of the region.
    XMoveWindow(display, rear, 40, 40);
    XMoveResizeWindow(display, front, 238, y, 385, 160);
    XRaiseWindow(display, front);
    XSync(display, 0);
    delay_ms(850);
    if (!probe_geometry(front, &x, &py) || x != 238 || py != y || !probe_geometry(rear, &rx, &ry) ||
        rx != 40 || ry != 40) {
        printf("PAIR_INVALID placement run=%d b=%d,%d a=%d,%d\n", trial, x, py, rx, ry);
        fflush(stdout);
        return 0;
    }
    XImage *reference = XGetImage(display, desktop, 50, y + 34, 184, 120, AllPlanes, ZPixmap);
    if (!reference)
        return 0;
    unsigned blue = 0, bright = 0, refblack = 0;
    for (int j = 0; j < 120; j++)
        for (int i = 0; i < 184; i++) {
            unsigned long v = XGetPixel(reference, i, j) & 0xffffff;
            blue += v == 0x256f95;
            bright += (v & 0xf0f0f0) == 0xf0f0f0;
            refblack += (v & 0xf0f0f0) == 0;
        }
    if ((y == 240 && blue != 22080) || (y == 40 && bright < 5000)) {
        printf("PAIR_INVALID reference run=%d blue=%u bright=%u refblack=%u\n", trial, blue, bright,
               refblack);
        fflush(stdout);
        XDestroyImage(reference);
        return 0;
    }
    XMoveResizeWindow(display, front, 40, y, 385, 160);
    XSync(display, 0);
    delay_ms(650);
    if (!probe_geometry(front, &x, &py) || x != 40 || py != y) {
        printf("PAIR_INVALID start run=%d b=%d,%d\n", trial, x, py);
        fflush(stdout);
        XDestroyImage(reference);
        return 0;
    }
    if (!XTranslateCoordinates(display, desktop, root, 0, 0, &ax, &ay, &child)) {
        XDestroyImage(reference);
        return 0;
    }
    XSelectInput(display, front, StructureNotifyMask);
    XSync(display, 0);
    XEvent e;
    while (XCheckWindowEvent(display, front, StructureNotifyMask, &e)) {
    }
    printf("PAIR_BEGIN i=%d y=%d refblack=%u blue=%u bright=%u\n", trial, y, refblack, blue, bright);
    fflush(stdout);

    int sx, sy, px = -1, py0 = -1;
    unsigned mask;
    XTestFakeMotionEvent(display, 0, ax + 129, ay + y + 12, 0);
    XSync(display, 0);
    delay_ms(80);
    XTestFakeMotionEvent(display, 0, ax + 130, ay + y + 12, 0);
    XSync(display, 0);
    delay_ms(140);
    Window rr, cc = None;
    if (!XQueryPointer(display, desktop, &rr, &cc, &sx, &sy, &px, &py0, &mask) ||
        px != 130 || py0 != y + 12 || cc != front) {
        printf("PAIR_INVALID hit i=%d wanted=130,%d actual=%d,%d child=%lu b=%lu\n", trial, y + 12, px,
               py0, cc, front);
        fflush(stdout);
        XDestroyImage(reference);
        return 0;
    }
    XImage *covered = XGetImage(display, desktop, 50, y + 34, 184, 120, AllPlanes, ZPixmap);
    if (!covered) {
        XDestroyImage(reference);
        return 0;
    }
    XTestFakeButtonEvent(display, 1, 1, 0);
    XSync(display, 0);
    delay_ms(90);
    int max_changed = 0, max_new_black = 0, max_permille = 0, geometry_backstep = 0, event_backstep = 0,
        pointer_backstep = 0, last_changed = 0, max_old_color = 0;
    int previous_x = 40, event_x = 40, previous_pointer = -1, frames = 0, moving = 0, path = 0;
    for (int pass = 0; pass < 27; pass++) {
        if (pass < 24)
            XTestFakeMotionEvent(display, 0, ax + 130 + (190 * (pass + 1)) / 24, ay + y + 12, 0);
        XSync(display, 0);
        delay_ms(18);
        int mx, my, sx, sy;
        unsigned mask;
        Window r, c;
        // Some X servers honor the grab. Rootless XWayland may interleave other clients here.
        XGrabServer(display);
        int valid_geometry = probe_geometry(front, &fx, &fy);
        int valid_pointer = XQueryPointer(display, desktop, &r, &c, &sx, &sy, &mx, &my, &mask);
        XImage *image = XGetImage(display, desktop, 50, y + 34, 184, 120, AllPlanes, ZPixmap);
        XUngrabServer(display);
        XFlush(display);
        if (!valid_geometry || !valid_pointer || !image) {
            if (image)
                XDestroyImage(image);
            break;
        }
        if (previous_x - fx > geometry_backstep)
            geometry_backstep = previous_x - fx;
        previous_x = fx;
        while (XCheckWindowEvent(display, front, StructureNotifyMask, &e)) {
            if (e.type == ConfigureNotify && !e.xconfigure.send_event) {
                int nx = e.xconfigure.x;
                if (event_x - nx > event_backstep)
                    event_backstep = event_x - nx;
                event_x = nx;
                path++;
            }
        }
        if (mask & Button1Mask) {
            if (previous_pointer >= 0 && previous_pointer - mx > pointer_backstep)
                pointer_backstep = previous_pointer - mx;
            previous_pointer = mx;
        }
        int count = fx - 50;
        if (count > 184)
            count = 184;
        if (count > 0 && fy == y) {
            int bad = 0, newblack = 0, old_color = 0;
            for (int j = 0; j < 120; j++)
                for (int i = 0; i < count; i++) {
                    unsigned long actual = XGetPixel(image, i, j) & 0xffffff,
                                  expected = XGetPixel(reference, i, j) & 0xffffff;
                    bad += actual != expected;
                    newblack += !(actual & 0xf0f0f0) && (expected & 0xf0f0f0) != 0;
                    old_color += actual != expected && (actual & 0xf0f0f0) &&
                                 actual == (XGetPixel(covered, i, j) & 0xffffff);
                }
            if (bad > max_changed)
                max_changed = bad;
            if (newblack > max_new_black)
                max_new_black = newblack;
            if (old_color > max_old_color)
                max_old_color = old_color;
            if (count >= 30 && 1000 * bad / (120 * count) > max_permille)
                max_permille = 1000 * bad / (120 * count);
            frames++;
            moving += (mask & Button1Mask) != 0;
            last_changed = bad;
        }
        XDestroyImage(image);
        if (pass != 26)
            delay_ms(3);
    }
    XTestFakeButtonEvent(display, 1, 0, 0);
    XSync(display, 0);
    delay_ms(400);
    int completed = probe_geometry(front, &fx, &fy) && fx == 230 && fy == y &&
                    moving > 0 && path > 0 && errors == initial_errors;
    printf("PAIR_END i=%d y=%d end=%d,%d samples=%d held=%d changes=%d ptrBack=%d geometryBack=%d "
           "eventBack=%d bad=%d black=%d oldColor=%d permille=%d lastBad=%d errors=%d valid=%d\n",
           trial, y, fx, fy, frames, moving, path, pointer_backstep, geometry_backstep, event_backstep,
           max_changed, max_new_black, max_old_color, max_permille, last_changed, errors, completed);
    fflush(stdout);
    XDestroyImage(reference);
    XDestroyImage(covered);
    return completed;
}

// A viewable, unredirected child gives BadMatch when asked for a named pixmap.
static int unavailable;
static int named_pixmap_error(Display *connection, XErrorEvent *event)
{
    if (event->error_code != BadMatch)
        return error(connection, event);
    unavailable = 1;
    return 0;
}

static int compare_repaint(Window desktop, Window rear, Window front)
{
    int major = 0, minor = 0;
    if (!XCompositeQueryVersion(display, &major, &minor) || (major == 0 && minor < 2))
        return 0;
    XImage *sample = XGetImage(display, desktop, 638, 310, 1, 1, AllPlanes, ZPixmap);
    if (!sample)
        return 0;
    unsigned long background = XGetPixel(sample, 0, 0);
    XDestroyImage(sample);
    if (background != 0x256f95)
        return 0;
    const char *phases[] = {"initial", "retained", "both", "fill", "explicit-none"};
    int serial = 0, complete = 1;
    for (unsigned phase = 0; phase < sizeof(phases) / sizeof(phases[0]); ++phase) {
        if (phase == 1)
            XCompositeRedirectSubwindows(display, desktop, CompositeRedirectAutomatic);
        if (phase == 2)
            XSetWindowBackground(display, desktop, background);
        if (phase == 3)
            XCompositeUnredirectSubwindows(display, desktop, CompositeRedirectAutomatic);
        if (phase == 4)
            XSetWindowBackgroundPixmap(display, desktop, None);
        XSync(display, False);
        if (errors)
            return 0;
        unavailable = 0;
        XSetErrorHandler(named_pixmap_error);
        Pixmap backing = XCompositeNameWindowPixmap(display, rear);
        XSync(display, False);
        XSetErrorHandler(error);
        if (errors)
            return 0;
        if (!unavailable)
            XFreePixmap(display, backing);
        printf("REPAINT phase=%s rearPixmap=%d bg=%lx\n", phases[phase], !unavailable, background);
        fflush(stdout);
        int flat = 0, overlap = 0;
        for (int round = 0; round < 5 && (flat < 3 || overlap < 3); ++round) {
            if (flat < 3)
                flat += measure(desktop, rear, front, 240, ++serial);
            if (overlap < 3)
                overlap += measure(desktop, rear, front, 40, ++serial);
        }
        complete &= (flat == 3 && overlap == 3);
        printf("REPAINT_SUM phase=%s flat=%d overlap=%d\n", phases[phase], flat, overlap);
        fflush(stdout);
    }
    return complete;
}

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "--compare-repaint"))) {
        fprintf(stderr, "usage: x11-exposed-region [--compare-repaint]\n");
        return 2;
    }
    display = XOpenDisplay(0);
    if (!display)
        return 1;
    XSetErrorHandler(error);
    Window root = DefaultRootWindow(display), desktop = 0, rear = 0, front = 0;
    for (int i = 0; i < 120; ++i) {
        desktop = find_window(root, "WineTong - Wine desktop", 3);
        if (desktop) {
            rear = find_window(desktop, "WineTong PE32+ desktop probe", 2);
            front = find_window(desktop, "WineTong PE32 desktop probe", 2);
        }
        if (rear && front)
            break;
        usleep(250000);
    }
    if (!front || !rear) {
        printf("WT_FAIL no windows desk=%lu a=%lu b=%lu\n", desktop, rear, front);
        return 2;
    }
    usleep(1000000);
    if (argc == 2) {
        int complete = compare_repaint(desktop, rear, front);
        printf("REPAINT_DONE complete=%d\n", complete);
        XCloseDisplay(display);
        return complete ? 0 : 1;
    }

    // y=240 exposes the desktop. y=40 exposes the PE32+ probe.
    const int heights[] = {240, 40, 40, 240, 240, 40, 40, 240, 240, 40, 40, 240};
    int complete = 1;
    for (unsigned i = 0; i < sizeof(heights) / sizeof(heights[0]); i++)
        complete &= measure(desktop, rear, front, heights[i], i + 1);
    printf("PAIR_DONE complete=%d\n", complete);
    fflush(stdout);
    XCloseDisplay(display);
    return complete ? 0 : 1;
}
