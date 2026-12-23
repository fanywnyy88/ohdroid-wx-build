// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>

int kms_open_card(void);

// Presents a small RGBA image through a 640x480 dumb buffer. The caller holds
// the display open for as long as it wants the frame on screen.
void kms_modeset_framebuffer(int fd, uint32_t framebuffer, unsigned width, unsigned height);
void kms_modeset_framebuffer_at(int fd, uint32_t framebuffer, unsigned x, unsigned y,
    unsigned width, unsigned height);
int kms_present_rgba(const uint8_t *rgba, unsigned width, unsigned height, bool bottom_up);

struct kms_flip {
    int card;
    uint32_t plane, crtc, fb_property, in_fence_property, out_fence_property;
};

struct kms_flip kms_find_active_flip(int card, uint32_t framebuffer);
int kms_commit_flip(struct kms_flip flip, uint32_t framebuffer, int in_fence);
int kms_sync_file_status(int fd);
void kms_wait_flip(int out_fence);
