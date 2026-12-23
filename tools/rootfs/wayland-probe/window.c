// SPDX-License-Identifier: GPL-2.0-or-later
#include "window.h"
#include "xdg-shell-client-protocol.h"

#include <poll.h>
#include <stdbool.h>
#include <string.h>

struct Window {
    struct wl_compositor *compositor;
    struct xdg_wm_base *shell;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    int32_t width;
    int32_t height;
    bool maximized;
    bool configured;
    bool closed;
};

static struct Window window;

static void global(void *unused, struct wl_registry *registry, uint32_t id, const char *name, uint32_t version)
{
    (void)unused;
    if (!strcmp(name, wl_compositor_interface.name))
        window.compositor = wl_registry_bind(registry, id, &wl_compositor_interface, version < 4 ? version : 4);
    else if (!strcmp(name, xdg_wm_base_interface.name))
        window.shell = wl_registry_bind(registry, id, &xdg_wm_base_interface, 1);
}

static void global_remove(void *unused, struct wl_registry *registry, uint32_t name)
{
    (void)unused;
    (void)registry;
    (void)name;
}

static void ping(void *unused, struct xdg_wm_base *shell, uint32_t serial)
{
    (void)unused;
    xdg_wm_base_pong(shell, serial);
}

static void configure_surface(void *unused, struct xdg_surface *surface, uint32_t serial)
{
    (void)unused;
    xdg_surface_ack_configure(surface, serial);
    window.configured = true;
}

static void configure_toplevel(void *unused, struct xdg_toplevel *toplevel, int32_t width,
    int32_t height, struct wl_array *states)
{
    (void)unused;
    (void)toplevel;
    window.width = width;
    window.height = height;
    window.maximized = false;
    uint32_t *state;
    wl_array_for_each(state, states) {
        if (*state == XDG_TOPLEVEL_STATE_MAXIMIZED)
            window.maximized = true;
    }
}

static void close_toplevel(void *unused, struct xdg_toplevel *toplevel)
{
    (void)unused;
    (void)toplevel;
    window.closed = true;
}

struct wl_surface *create_wayland_window(struct wl_display *display, const char *title, bool fullscreen)
{
    const struct wl_registry_listener registry_listener = {global, global_remove};
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    const int registry_status = wl_display_roundtrip(display);
    wl_registry_destroy(registry);
    if (registry_status < 0 || !window.compositor || !window.shell)
        return NULL;

    static const struct xdg_wm_base_listener shell_listener = {.ping = ping};
    static const struct xdg_surface_listener surface_listener = {.configure = configure_surface};
    static const struct xdg_toplevel_listener toplevel_listener = {
        .configure = configure_toplevel, .close = close_toplevel};
    xdg_wm_base_add_listener(window.shell, &shell_listener, NULL);
    window.surface = wl_compositor_create_surface(window.compositor);
    window.xdg_surface = xdg_wm_base_get_xdg_surface(window.shell, window.surface);
    xdg_surface_add_listener(window.xdg_surface, &surface_listener, NULL);
    window.toplevel = xdg_surface_get_toplevel(window.xdg_surface);
    xdg_toplevel_add_listener(window.toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_title(window.toplevel, title);
    if (fullscreen)
        xdg_toplevel_set_fullscreen(window.toplevel, NULL);
    wl_surface_commit(window.surface);
    while (!window.configured && !window.closed) {
        if (wl_display_dispatch(display) < 0)
            return NULL;
    }
    return window.configured && !window.closed ? window.surface : NULL;
}

void dispatch_wayland_window(struct wl_display *display)
{
    while (!window.closed && wl_display_dispatch(display) >= 0) {}
}

bool resize_wayland_window(struct wl_display *display, bool maximized, uint32_t *width, uint32_t *height)
{
    window.configured = false;
    if (maximized)
        xdg_toplevel_set_maximized(window.toplevel);
    else
        xdg_toplevel_unset_maximized(window.toplevel);
    if (wl_display_roundtrip(display) < 0)
        return false;
    struct pollfd fd = {.fd = wl_display_get_fd(display), .events = POLLIN};
    while (!window.closed && (!window.configured || window.maximized != maximized)) {
        if (poll(&fd, 1, 2000) != 1 || !(fd.revents & POLLIN) || wl_display_dispatch(display) < 0)
            return false;
    }
    if (window.closed)
        return false;
    if (window.width > 0 && window.height > 0) {
        *width = (uint32_t)window.width;
        *height = (uint32_t)window.height;
    }
    return true;
}

void destroy_wayland_window(void)
{
    xdg_toplevel_destroy(window.toplevel);
    xdg_surface_destroy(window.xdg_surface);
    wl_surface_destroy(window.surface);
    xdg_wm_base_destroy(window.shell);
    wl_compositor_destroy(window.compositor);
    window = (struct Window){0};
}
