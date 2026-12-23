// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "kms_scanout.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

enum { Width = 640, Height = 480 };

static void require(bool condition, const char *step)
{
    if (!condition) {
        fprintf(stderr, "UML_GPU_SCANOUT_ERROR stage=%s\n", step);
        exit(EXIT_FAILURE);
    }
}

int kms_open_card(void)
{
    const char *path = getenv("UML_KMS_CARD");
    return open(path ? path : "/dev/dri/card0", O_RDWR | O_CLOEXEC);
}

void kms_modeset_framebuffer_at(int fd, uint32_t framebuffer, unsigned x, unsigned y,
    unsigned width, unsigned height)
{
    drmModeRes *res = drmModeGetResources(fd);
    require(res && res->count_connectors == 1 && res->count_crtcs == 1, "kms-resources");
    uint32_t id = res->connectors[0];
    drmModeConnector *connector = drmModeGetConnector(fd, id);
    require(connector, "kms-connector");
    drmModeModeInfo *mode = NULL;
    for (int i = 0; i < connector->count_modes; ++i) {
        if (connector->modes[i].hdisplay == width && connector->modes[i].vdisplay == height) {
            mode = &connector->modes[i];
            break;
        }
    }
    require(mode, "kms-mode");
    require(!drmModeSetCrtc(fd, res->crtcs[0], framebuffer, x, y, &id, 1, mode), "kms-set-crtc");
    drmModeFreeConnector(connector);
    drmModeFreeResources(res);
}

void kms_modeset_framebuffer(int fd, uint32_t framebuffer, unsigned width, unsigned height)
{
    kms_modeset_framebuffer_at(fd, framebuffer, 0, 0, width, height);
}

int kms_present_rgba(const uint8_t *rgba, unsigned width, unsigned height, bool bottom_up)
{
    const int fd = kms_open_card();
    require(fd >= 0, "open-kms");
    struct drm_mode_create_dumb dumb = {.width = Width, .height = Height, .bpp = 32};
    require(drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb) == 0, "kms-create-dumb");
    struct drm_mode_map_dumb mapping = {.handle = dumb.handle};
    require(drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mapping) == 0, "kms-map-dumb");
    void *pixels = mmap(NULL, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mapping.offset);
    require(pixels != MAP_FAILED, "kms-mmap");
    for (unsigned y = 0; y < Height; ++y) {
        uint32_t *row = (uint32_t *)((char *)pixels + y * dumb.pitch);
        for (unsigned x = 0; x < Width; ++x) {
            const unsigned source_y = bottom_up ? height - 1 - y * height / Height : y * height / Height;
            const uint8_t *pixel = rgba + (source_y * width + x * width / Width) * 4;
            row[x] = ((uint32_t)pixel[0] << 16) | ((uint32_t)pixel[1] << 8) | pixel[2];
        }
    }
    uint32_t framebuffer;
    const uint32_t handles[4] = {dumb.handle}, pitches[4] = {dumb.pitch}, offsets[4] = {0};
    require(!drmModeAddFB2(fd, Width, Height, DRM_FORMAT_XRGB8888, handles, pitches, offsets, &framebuffer, 0),
        "kms-add-fb");
    kms_modeset_framebuffer(fd, framebuffer, Width, Height);
    return fd;
}

static uint32_t kms_property(int card, uint32_t object, uint32_t type, const char *name)
{
    drmModeObjectProperties *list = drmModeObjectGetProperties(card, object, type);
    require(list != NULL, "atomic-properties");
    uint32_t id = 0;
    for (uint32_t i = 0; i < list->count_props; ++i) {
        drmModePropertyRes *property = drmModeGetProperty(card, list->props[i]);
        require(property != NULL, "atomic-get-property");
        if (!strcmp(property->name, name))
            id = property->prop_id;
        drmModeFreeProperty(property);
        if (id)
            break;
    }
    drmModeFreeObjectProperties(list);
    require(id != 0, name);
    return id;
}

static drmModePlane *kms_active_plane(int card, uint32_t framebuffer)
{
    drmModePlaneRes *list = drmModeGetPlaneResources(card);
    require(list != NULL, "atomic-planes");
    drmModePlane *active = NULL;
    for (uint32_t i = 0; i < list->count_planes; ++i) {
        drmModePlane *plane = drmModeGetPlane(card, list->planes[i]);
        require(plane != NULL, "atomic-get-plane");
        if (plane->fb_id == framebuffer && plane->crtc_id) {
            active = plane;
            break;
        }
        drmModeFreePlane(plane);
    }
    drmModeFreePlaneResources(list);
    require(active != NULL, "atomic-active-plane");
    return active;
}

struct kms_flip kms_find_active_flip(int card, uint32_t framebuffer)
{
    drmModePlane *plane = kms_active_plane(card, framebuffer);
    const uint32_t plane_id = plane->plane_id, crtc_id = plane->crtc_id;
    drmModeFreePlane(plane);
    return (struct kms_flip){card, plane_id, crtc_id,
        kms_property(card, plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID"),
        kms_property(card, plane_id, DRM_MODE_OBJECT_PLANE, "IN_FENCE_FD"),
        kms_property(card, crtc_id, DRM_MODE_OBJECT_CRTC, "OUT_FENCE_PTR")};
}

int kms_commit_flip(struct kms_flip flip, uint32_t framebuffer, int in_fence)
{
    drmModeAtomicReq *request = drmModeAtomicAlloc();
    require(request != NULL, "flips-alloc-atomic");
    int out_fence = -1;
    require(drmModeAtomicAddProperty(request, flip.plane, flip.fb_property, framebuffer) >= 0 &&
        drmModeAtomicAddProperty(request, flip.crtc, flip.out_fence_property, (uintptr_t)&out_fence) >= 0,
        "flips-add-atomic-properties");
    if (in_fence >= 0)
        require(drmModeAtomicAddProperty(request, flip.plane, flip.in_fence_property, in_fence) >= 0,
            "flips-add-input-fence");
    require(!drmModeAtomicCommit(flip.card, request, DRM_MODE_ATOMIC_NONBLOCK, NULL) && out_fence >= 0,
        "flips-atomic-commit");
    drmModeAtomicFree(request);
    return out_fence;
}

int kms_sync_file_status(int fd)
{
    struct sync_file_info info = {0};
    require(!ioctl(fd, SYNC_IOC_FILE_INFO, &info), "flips-sync-file-info");
    return info.status;
}

void kms_wait_flip(int out_fence)
{
    struct pollfd reply = {.fd = out_fence, .events = POLLIN};
    require(poll(&reply, 1, 5000) == 1 && reply.revents == POLLIN &&
        kms_sync_file_status(out_fence) == 1, "flips-out-fence");
    close(out_fence);
}
