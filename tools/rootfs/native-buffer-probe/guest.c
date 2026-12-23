// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "vulkan_native_buffer_protocol.h"

#include <drm.h>
#include <drm_fourcc.h>
#include <virtgpu_drm.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static void require(bool success, const char *step)
{
    if (success)
        return;
    fprintf(stderr, "UML_NATIVE_BUFFER_GUEST_ERROR stage=%s errno=%d\n", step, errno);
    exit(EXIT_FAILURE);
}

struct buffer {
    uint32_t selector;
    uint32_t handle;
    volatile uint32_t *data;
    size_t size;
};

static struct buffer map_buffer(int fd, uint32_t selector, size_t size)
{
    struct drm_virtgpu_resource_create_blob blob = {
        .blob_mem = VIRTGPU_BLOB_MEM_HOST3D, .blob_flags = VIRTGPU_BLOB_FLAG_USE_MAPPABLE,
        .blob_id = selector, .size = size};
    require(!ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB, &blob) && blob.bo_handle, "create-blob");
    struct drm_virtgpu_map map = {.handle = blob.bo_handle};
    require(!ioctl(fd, DRM_IOCTL_VIRTGPU_MAP, &map), "map-blob-ioctl");
    void *address = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, map.offset);
    require(address != MAP_FAILED, "mmap");
    return (struct buffer){selector, blob.bo_handle, address, size};
}

static void fill_buffer(struct buffer buffer, uint32_t value)
{
    for (size_t i = 0; i < buffer.size / sizeof(*buffer.data); ++i)
        buffer.data[i] = value;
}

static void check_buffer(struct buffer buffer, uint32_t value, const char *step)
{
    for (size_t i = 0; i < buffer.size / sizeof(*buffer.data); ++i) {
        if (buffer.data[i] != value) {
            fprintf(stderr, "UML_NATIVE_BUFFER_GUEST_ERROR stage=%s blob=%u offset=%zu got=%08x\n",
                step, buffer.selector, i * sizeof(*buffer.data), buffer.data[i]);
            exit(EXIT_FAILURE);
        }
    }
}

static void submit_exchange(int fd, struct buffer buffer)
{
    uint32_t command[] = {UML_NATIVE_BUFFER_EXCHANGE, buffer.selector};
    struct drm_virtgpu_execbuffer exec = {
        .flags = VIRTGPU_EXECBUF_FENCE_FD_OUT, .size = sizeof(command),
        .command = (uintptr_t)&command, .num_bo_handles = 1,
        .bo_handles = (uintptr_t)&buffer.handle, .fence_fd = -1};
    require(!ioctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &exec) && exec.fence_fd >= 0, "submit");
    struct pollfd fence = {.fd = exec.fence_fd, .events = POLLIN};
    require(poll(&fence, 1, 5000) == 1 && (fence.revents & POLLIN), "fence");
    close(exec.fence_fd);
}

static void exchange(int fd, struct buffer buffer)
{
    fill_buffer(buffer, UML_NATIVE_BUFFER_INPUT);
    submit_exchange(fd, buffer);
    check_buffer(buffer, UML_NATIVE_BUFFER_OUTPUT, "vulkan-exchange");
}

static void release_buffer(int fd, struct buffer buffer)
{
    require(!munmap((void *)buffer.data, buffer.size), "munmap");
    struct drm_gem_close release = {.handle = buffer.handle};
    require(!ioctl(fd, DRM_IOCTL_GEM_CLOSE, &release), "release-blob");
}

static void sync_dma_buf(int fd, uint64_t flags, const char *step)
{
    struct dma_buf_sync sync = {.flags = flags};
    int ret;
    do {
        ret = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    } while (ret < 0 && (errno == EINTR || errno == EAGAIN));
    require(!ret, step);
}

static void check_prime(int render, struct buffer original)
{
    struct drm_virtgpu_resource_info source = {.bo_handle = original.handle};
    require(!ioctl(render, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &source) && source.res_handle,
        "prime-source-resource");
    struct drm_prime_handle shared = {.handle = original.handle, .flags = DRM_CLOEXEC | DRM_RDWR, .fd = -1};
    require(!ioctl(render, DRM_IOCTL_PRIME_HANDLE_TO_FD, &shared) && shared.fd >= 0, "prime-export");

    int card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    require(card >= 0, "prime-open-kms-card");
    struct drm_prime_handle imported = {.fd = shared.fd};
    require(!ioctl(card, DRM_IOCTL_PRIME_FD_TO_HANDLE, &imported) && imported.handle, "prime-import");
    struct drm_virtgpu_resource_info destination = {.bo_handle = imported.handle};
    require(!ioctl(card, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &destination) &&
        destination.res_handle == source.res_handle && destination.size == source.size &&
        destination.blob_mem == source.blob_mem, "prime-resource-identity");

    void *address = mmap(NULL, UML_NATIVE_BUFFER_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shared.fd, 0);
    require(address != MAP_FAILED, "prime-mmap");
    const struct buffer alias = {original.selector, original.handle, address, original.size};
    sync_dma_buf(shared.fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE, "prime-write-start");
    fill_buffer(alias, UML_NATIVE_BUFFER_INPUT);
    sync_dma_buf(shared.fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE, "prime-write-end");
    submit_exchange(render, original);

    sync_dma_buf(shared.fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ, "prime-read-start");
    check_buffer(alias, UML_NATIVE_BUFFER_OUTPUT, "prime-vulkan-exchange");
    sync_dma_buf(shared.fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ, "prime-read-end");
    check_buffer(original, UML_NATIVE_BUFFER_OUTPUT, "prime-original-alias");
    require(!munmap(address, UML_NATIVE_BUFFER_SIZE), "prime-munmap");
    struct drm_gem_close release = {.handle = imported.handle};
    require(!ioctl(card, DRM_IOCTL_GEM_CLOSE, &release), "prime-release");
    close(card);
    close(shared.fd);
    puts("UML_NATIVE_BUFFER_GUEST_PRIME=pass");
}

static struct drm_mode_crtc find_kms_mode(int card, uint32_t *connector)
{
    uint32_t crtc = 0;
    struct drm_mode_card_res resources = {.crtc_id_ptr = (uintptr_t)&crtc,
        .connector_id_ptr = (uintptr_t)connector, .count_crtcs = 1, .count_connectors = 1};
    require(!ioctl(card, DRM_IOCTL_MODE_GETRESOURCES, &resources) &&
        resources.count_connectors == 1 && resources.count_crtcs == 1 && *connector && crtc, "kms-resources");

    struct drm_mode_get_connector output = {.connector_id = *connector};
    require(!ioctl(card, DRM_IOCTL_MODE_GETCONNECTOR, &output), "kms-mode-count");
    const uint32_t mode_count = output.count_modes;
    require(mode_count > 0, "kms-no-modes");
    struct drm_mode_modeinfo *modes = calloc(mode_count, sizeof(*modes));
    require(modes, "kms-allocate-modes");
    output.modes_ptr = (uintptr_t)modes;
    output.count_props = output.count_encoders = 0;
    require(!ioctl(card, DRM_IOCTL_MODE_GETCONNECTOR, &output) && output.count_modes <= mode_count, "kms-get-modes");
    struct drm_mode_crtc result = {.set_connectors_ptr = (uintptr_t)connector, .count_connectors = 1, .crtc_id = crtc};
    for (uint32_t i = 0; i < output.count_modes; ++i) {
        if (modes[i].hdisplay == UML_NATIVE_BUFFER_SCANOUT_WIDTH &&
            modes[i].vdisplay == UML_NATIVE_BUFFER_SCANOUT_HEIGHT) {
            result.mode_valid = 1;
            result.mode = modes[i];
            break;
        }
    }
    free(modes);
    require(result.mode_valid, "kms-scanout-mode");
    return result;
}

static uint32_t create_framebuffer(int card, struct buffer buffer, unsigned index)
{
    static const uint32_t colors[] = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff};
    for (unsigned y = 0; y < UML_NATIVE_BUFFER_SCANOUT_HEIGHT; ++y) {
        for (unsigned x = 0; x < UML_NATIVE_BUFFER_SCANOUT_WIDTH; ++x)
            buffer.data[y * UML_NATIVE_BUFFER_SCANOUT_WIDTH + x] = colors[(x / 160 + index) % 4];
    }
    struct drm_mode_fb_cmd2 add = {.width = UML_NATIVE_BUFFER_SCANOUT_WIDTH,
        .height = UML_NATIVE_BUFFER_SCANOUT_HEIGHT, .pixel_format = DRM_FORMAT_ARGB8888,
        .handles = {buffer.handle}, .pitches = {UML_NATIVE_BUFFER_SCANOUT_WIDTH * 4}};
    require(!ioctl(card, DRM_IOCTL_MODE_ADDFB2, &add) && add.fb_id, "kms-add-blob-framebuffer");
    return add.fb_id;
}

static void flip_blob_frames(void)
{
    const int card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    require(card >= 0, "kms-open");
    uint32_t connector = 0;
    struct drm_mode_crtc mode = find_kms_mode(card, &connector);
    const struct buffer first = map_buffer(card, UML_NATIVE_BUFFER_BLOB_COUNT + 1, UML_NATIVE_BUFFER_SCANOUT_SIZE);
    const struct buffer second = map_buffer(card, UML_NATIVE_BUFFER_BLOB_COUNT + 2, UML_NATIVE_BUFFER_SCANOUT_SIZE);
    uint32_t frames[] = {create_framebuffer(card, first, 0), create_framebuffer(card, second, 1)};
    mode.fb_id = frames[0];
    require(!ioctl(card, DRM_IOCTL_MODE_SETCRTC, &mode), "kms-set-blob");
    for (unsigned i = 1; i < 16; ++i) {
        struct drm_mode_crtc_page_flip flip = {.crtc_id = mode.crtc_id,
            .fb_id = frames[i % 2], .flags = DRM_MODE_PAGE_FLIP_EVENT, .user_data = i};
        require(!ioctl(card, DRM_IOCTL_MODE_PAGE_FLIP, &flip), "kms-flip-blob");
        struct pollfd ready = {.fd = card, .events = POLLIN};
        require(poll(&ready, 1, 2000) == 1 && (ready.revents & POLLIN), "kms-wait-flip");
        struct drm_event_vblank event;
        require(read(card, &event, sizeof(event)) == sizeof(event) && event.base.type == DRM_EVENT_FLIP_COMPLETE &&
            event.user_data == i, "kms-flip-event");
    }
    require(!ioctl(card, DRM_IOCTL_MODE_RMFB, &frames[0]), "kms-drop-old-frame");
    release_buffer(card, first);
    puts("UML_NATIVE_BUFFER_GUEST_KMS_FLIPS=16");
    // Holding the last framebuffer here allows the host to validate the visible pixels.
}

int main(void)
{
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    require(fd >= 0, "open-render-node");
    uint64_t host_visible = 0;
    struct drm_virtgpu_getparam parameter = {.param = VIRTGPU_PARAM_HOST_VISIBLE,
        .value = (uintptr_t)&host_visible};
    require(!ioctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &parameter) && host_visible, "host-visible");

    struct buffer first = map_buffer(fd, 1, UML_NATIVE_BUFFER_SIZE);
    struct buffer second = map_buffer(fd, 2, UML_NATIVE_BUFFER_SIZE);
    check_prime(fd, first);
    fill_buffer(second, 0x13579bdf);
    for (unsigned round = 1; round <= 3; ++round) {
        exchange(fd, first);
        check_buffer(second, round == 1 ? 0x13579bdf : UML_NATIVE_BUFFER_OUTPUT, "second-isolated");
        exchange(fd, second);
        check_buffer(first, UML_NATIVE_BUFFER_OUTPUT, "first-isolated");
        printf("UML_NATIVE_BUFFER_GUEST_ROUND=%u\n", round);
    }
    release_buffer(fd, first);
    exchange(fd, second);
    puts("UML_NATIVE_BUFFER_GUEST_SURVIVOR=pass");
    first = map_buffer(fd, 1, UML_NATIVE_BUFFER_SIZE);
    exchange(fd, first);
    check_buffer(second, UML_NATIVE_BUFFER_OUTPUT, "survivor-isolated");
    release_buffer(fd, first);
    release_buffer(fd, second);
    close(fd);
    flip_blob_frames();
    puts("UML_NATIVE_BUFFER_GUEST_RESULT=pass");
    fflush(stdout);
    for (;;)
        pause();
}
