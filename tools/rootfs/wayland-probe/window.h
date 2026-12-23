// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <wayland-client.h>
#include <stdbool.h>
#include <stdint.h>

struct wl_surface *create_wayland_window(struct wl_display *display, const char *title, bool fullscreen);
void dispatch_wayland_window(struct wl_display *display);
bool resize_wayland_window(struct wl_display *display, bool maximized, uint32_t *width, uint32_t *height);
void destroy_wayland_window(void);
