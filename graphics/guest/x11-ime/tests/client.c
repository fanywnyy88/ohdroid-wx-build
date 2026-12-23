// SPDX-License-Identifier: GPL-2.0-or-later
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <locale.h>
#include <poll.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    setlocale(LC_ALL, "");
    if (!XSetLocaleModifiers("")) return 1;
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) return 2;
    XIM im = XOpenIM(dpy, NULL, NULL, NULL);
    if (!im) return 3;
    Window window = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 50, 50, 0, 0, 0);
    XSelectInput(dpy, window, KeyPressMask | KeyReleaseMask);
    XMapWindow(dpy, window);
    XSync(dpy, False);
    XSetInputFocus(dpy, window, RevertToParent, CurrentTime);
    XIC ic = XCreateIC(im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing,
                       XNClientWindow, window, XNFocusWindow, window, NULL);
    if (!ic) return 4;
    XSetICFocus(ic);
    XFlush(dpy);
    puts("ready");
    fflush(stdout);
    struct pollfd events[] = {{ConnectionNumber(dpy), POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    for (;;) {
        while (XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            if (XFilterEvent(&e, None) || e.type != KeyPress) continue;
            KeySym key;
            Status status;
            char text[4096];
            int n = Xutf8LookupString(ic, &e.xkey, text, sizeof(text) - 1, &key, &status);
            if ((status == XLookupKeySym || status == XLookupBoth) && key == XK_BackSpace) {
                puts("BackSpace");
                fflush(stdout);
            } else if (n > 0 && n < (int)sizeof(text)) {
                text[n] = 0;
                puts(text);
                fflush(stdout);
            }
        }
        if (poll(events, 2, 3000) <= 0) return 5;
        if (events[1].revents) {
            char op;
            if (read(STDIN_FILENO, &op, 1) != 1 || op == 'q') break;
            if (op == 'u') XUnsetICFocus(ic);
            if (op == 'f') XSetICFocus(ic);
            XFlush(dpy);
        }
    }
    XDestroyIC(ic);
    XCloseIM(im);
    XCloseDisplay(dpy);
}
