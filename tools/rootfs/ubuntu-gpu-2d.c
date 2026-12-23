// SPDX-License-Identifier: GPL-2.0-or-later
#define _POSIX_C_SOURCE 200809L
#include <drm.h>
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <xf86drmMode.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum { Width = 640, Height = 480, Frames = 120 };

struct buffer {
    struct drm_mode_create_dumb layout;
    uint32_t *pixels;
    uint32_t framebuffer;
};

static void require(bool success, const char *stage)
{
    if (!success) {
        fprintf(stderr, "UML_GPU_2D_ERROR stage=%s errno=%d\n", stage, errno);
        exit(1);
    }
}

static uint32_t display_mode(int fd, uint32_t *crtc, struct drm_mode_modeinfo *mode)
{
    uint32_t crtcs[8], connectors[8];
    struct drm_mode_card_res resources = {
        .crtc_id_ptr = (uintptr_t)crtcs,
        .connector_id_ptr = (uintptr_t)connectors,
        .count_crtcs = 8,
        .count_connectors = 8,
    };
    require(ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &resources) == 0, "get-resources");
    errno = ENODEV;
    require(resources.count_crtcs == 1 && resources.count_connectors == 1, "one-scanout");
    *crtc = crtcs[0];

    // A count-only query probes the connector before reading its cached modes.
    struct drm_mode_get_connector probe = {.connector_id = connectors[0]};
    require(ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &probe) == 0, "probe-connector");
    struct drm_mode_modeinfo modes[64];
    struct drm_mode_get_connector connector = {
        .connector_id = connectors[0],
        .modes_ptr = (uintptr_t)modes,
        .count_modes = 64,
    };
    require(ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &connector) == 0, "get-connector");
    errno = ENODEV;
    require(connector.connection == DRM_MODE_CONNECTED && connector.count_modes <= 64, "connected");
    for (uint32_t index = 0; index < connector.count_modes; ++index) {
        if (modes[index].hdisplay == Width && modes[index].vdisplay == Height) {
            *mode = modes[index];
            return connectors[0];
        }
    }
    require(false, "640x480-mode");
    return 0;
}

static struct buffer create_buffer(int fd)
{
    struct buffer buffer = {.layout = {.width = Width, .height = Height, .bpp = 32}};
    require(ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &buffer.layout) == 0, "create-dumb");
    struct drm_mode_map_dumb map = {.handle = buffer.layout.handle};
    require(ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) == 0, "map-dumb");
    buffer.pixels = mmap(NULL, buffer.layout.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, map.offset);
    require(buffer.pixels != MAP_FAILED, "mmap-dumb");
    struct drm_mode_fb_cmd2 description = {
        .width = Width,
        .height = Height,
        .pixel_format = DRM_FORMAT_XRGB8888,
        .handles = {buffer.layout.handle},
        .pitches = {buffer.layout.pitch},
    };
    require(ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &description) == 0, "add-fb");
    buffer.framebuffer = description.fb_id;
    return buffer;
}

static void paint(struct buffer *buffer, unsigned frame)
{
    static const uint32_t colors[] = {0xe33928, 0x2fba64, 0x297de8, 0xf7ce45};
    for (unsigned y = 0; y < Height; ++y) {
        uint32_t *row = buffer->pixels + y * (buffer->layout.pitch / sizeof(uint32_t));
        for (unsigned x = 0; x < Width; ++x) {
            const unsigned quadrant = 2 * (y >= Height / 2) + (x >= Width / 2);
            row[x] = colors[quadrant];
        }
    }
    // Encode the frame number in eight bars, least significant bit first.
    for (unsigned y = 20; y < 52; ++y) {
        uint32_t *row = buffer->pixels + y * (buffer->layout.pitch / sizeof(uint32_t));
        for (unsigned bit = 0; bit < 8; ++bit) {
            for (unsigned x = 24 + bit * 24; x < 42 + bit * 24; ++x)
                row[x] = frame & (1U << bit) ? 0xffffff : 0x000000;
        }
    }
}

static void flip(int fd, uint32_t crtc, uint32_t framebuffer, unsigned frame)
{
    struct drm_mode_crtc_page_flip request = {
        .crtc_id = crtc,
        .fb_id = framebuffer,
        .flags = DRM_MODE_PAGE_FLIP_EVENT,
        .user_data = frame,
    };
    require(ioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &request) == 0, "page-flip");
    struct pollfd events = {.fd = fd, .events = POLLIN};
    const int ready = poll(&events, 1, 2000);
    if (ready == 0)
        errno = ETIMEDOUT;
    require(ready > 0 && (events.revents & POLLIN), "flip-poll");
    struct drm_event_vblank event = {0};
    const ssize_t length = read(fd, &event, sizeof(event));
    require(length == sizeof(event) && event.base.type == DRM_EVENT_FLIP_COMPLETE &&
        event.user_data == frame, "flip-event");
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    require(fd >= 0, "open-card");
    uint32_t crtc;
    struct drm_mode_modeinfo mode;
    const uint32_t connector = display_mode(fd, &crtc, &mode);
    struct buffer buffers[] = {create_buffer(fd), create_buffer(fd)};
    paint(&buffers[0], 1);
    struct drm_mode_crtc configuration = {
        .set_connectors_ptr = (uintptr_t)&connector,
        .count_connectors = 1,
        .crtc_id = crtc,
        .fb_id = buffers[0].framebuffer,
        .mode_valid = 1,
        .mode = mode,
    };
    require(ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &configuration) == 0, "modeset");
    puts("UML_GPU_2D_DRAWING=640x480");
    for (unsigned frame = 2; frame <= Frames; ++frame) {
        const struct timespec delay = {.tv_nsec = 250000000};
        nanosleep(&delay, NULL);
        struct buffer *next = &buffers[(frame - 1) % 2];
        paint(next, frame);
        flip(fd, crtc, next->framebuffer, frame);
        if (frame % 8 == 0)
            printf("UML_GPU_2D_GUEST_FRAME=%u\n", frame);
    }
    printf("UML_GPU_2D_DONE=%d\n", Frames);
    close(fd);
    return 0;
}
