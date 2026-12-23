// SPDX-License-Identifier: GPL-2.0-or-later
#define _POSIX_C_SOURCE 200809L
#include <xcb/xcb.h>

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static xcb_connection_t *connection;
static xcb_window_t window;
static xcb_gcontext_t gc;
static unsigned run;
static const xcb_rectangle_t small = {36, 44, 48, 48};
static const xcb_rectangle_t large = {0, 0, 1024, 640};
static const uint32_t small_colors[] = {0xf3bd3a, 0xff662b, 0xd82657};
static const uint32_t large_colors[] = {0x417e91, 0x6c4792, 0x36704e};
static const uint32_t key_colors[] = {0xb9ec38, 0x4ae8bf};
enum { Samples = 180, Warmup = 30, Keys = 10 };

static uint64_t nanos(clockid_t clock)
{
    struct timespec time;
    if (clock_gettime(clock, &time))
        exit(EXIT_FAILURE);
    return (uint64_t)time.tv_sec * 1000000000 + time.tv_nsec;
}

static void status(const char *event, const char *scene)
{
    printf("{\"event\":\"%s\",\"run\":%u,\"scene\":\"%s\",\"wall_us\":%llu}\n",
        event, run, scene, (unsigned long long)(nanos(CLOCK_REALTIME) / 1000));
}

static void confirm_server(void)
{
    xcb_get_input_focus_reply_t *reply = xcb_get_input_focus_reply(connection, xcb_get_input_focus(connection), NULL);
    if (!reply)
        exit(EXIT_FAILURE);
    free(reply);
}

static void paint(const xcb_rectangle_t *area, uint32_t rgb)
{
    xcb_change_gc(connection, gc, XCB_GC_FOREGROUND, &rgb);
    xcb_poly_fill_rectangle(connection, window, gc, 1, area);
    confirm_server();
}

static void periodic(const char *scene, const xcb_rectangle_t *area, const uint32_t *colors)
{
    uint64_t deadline = nanos(CLOCK_MONOTONIC);
    paint(&large, 0x192534);
    for (unsigned frame = 0; frame < Samples + Warmup; ++frame) {
        const uint64_t begin = nanos(CLOCK_MONOTONIC);
        if (frame == Warmup)
            status("begin", scene);
        const uint32_t rgb = colors[frame % 3];
        paint(area, rgb);
        const uint64_t end = nanos(CLOCK_MONOTONIC);
        if (frame >= Warmup)
            printf("{\"event\":\"sample\",\"run\":%u,\"scene\":\"%s\",\"frame\":%u,\"rgb\":\"%06x\",\"wall_us\":%llu,\"server_us\":%llu}\n",
                run, scene, frame - Warmup, rgb, (unsigned long long)(nanos(CLOCK_REALTIME) / 1000),
                (unsigned long long)((end - begin) / 1000));
        deadline += 33333333;
        if (deadline < end)
            deadline = end + 33333333;
        const struct timespec when = {.tv_sec = (time_t)(deadline / 1000000000), .tv_nsec = (long)(deadline % 1000000000)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &when, NULL) == EINTR) {}
    }
    status("end", scene);
}

static void on_key(void)
{
    paint(&large, 0x192534);
    paint(&small, key_colors[0]);
    xcb_set_input_focus(connection, XCB_INPUT_FOCUS_PARENT, window, XCB_CURRENT_TIME);
    confirm_server();
    status("begin", "key");
    unsigned frames = 0;
    struct pollfd incoming = {.fd = xcb_get_file_descriptor(connection), .events = POLLIN};
    while (frames < Keys) {
        xcb_generic_event_t *event = xcb_poll_for_event(connection);
        if (!event) {
            if (xcb_connection_has_error(connection) || poll(&incoming, 1, 12000) != 1)
                exit(EXIT_FAILURE);
            continue;
        }
        if ((event->response_type & 127) == XCB_KEY_PRESS && ((xcb_key_press_event_t *)event)->detail == 75) {
            const uint64_t begin = nanos(CLOCK_MONOTONIC);
            const uint32_t rgb = key_colors[(frames + 1) % 2];
            paint(&small, rgb);
            printf("{\"event\":\"sample\",\"run\":%u,\"scene\":\"key\",\"frame\":%u,\"rgb\":\"%06x\",\"wall_us\":%llu,\"server_us\":%llu}\n",
                run, frames++, rgb, (unsigned long long)(nanos(CLOCK_REALTIME) / 1000),
                (unsigned long long)((nanos(CLOCK_MONOTONIC) - begin) / 1000));
        }
        free(event);
    }
    status("end", "key");
}

int main(int argc, char **argv)
{
    if ((argc != 2 && (argc != 3 || strcmp(argv[2], "--no-key"))) ||
            (run = strtoul(argv[1], NULL, 10)) < 1 || run > 3) {
        fprintf(stderr, "usage: %s RUN_NUMBER [--no-key]\n", argv[0]);
        return EXIT_FAILURE;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    connection = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(connection))
        return EXIT_FAILURE;
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
    window = xcb_generate_id(connection);
    const uint32_t attrs[] = {0x192534, XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_STRUCTURE_NOTIFY};
    xcb_void_cookie_t result = xcb_create_window_checked(connection, XCB_COPY_FROM_PARENT, window,
        screen->root, 120, 120, large.width, large.height, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
        screen->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, attrs);
    xcb_generic_error_t *error = xcb_request_check(connection, result);
    if (error) {
        free(error);
        return EXIT_FAILURE;
    }
    const char title[] = "Ulix M5 benchmark";
    xcb_change_property(connection, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_NAME,
        XCB_ATOM_STRING, 8, sizeof(title) - 1, title);
    gc = xcb_generate_id(connection);
    xcb_create_gc(connection, gc, window, 0, NULL);
    xcb_map_window(connection, window);
    confirm_server();
    periodic("small", &small, small_colors);
    periodic("large", &large, large_colors);
    if (argc == 2)
        on_key();
    status("done", "all");
    xcb_free_gc(connection, gc);
    xcb_destroy_window(connection, window);
    confirm_server();
    xcb_disconnect(connection);
    return EXIT_SUCCESS;
}
