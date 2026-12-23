// SPDX-License-Identifier: GPL-2.0-or-later
// Write every destination buffer to a file for bytewise comparison across CPUs.
#include <pixman.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { width = 189, height = 123, stride = 197, mask_stride = 196 };
static uint32_t source[height][stride], destination[height][stride];
static uint32_t mask_words[height][mask_stride / 4];

int main(int argc, char **argv)
{
    if (argc != 3 || (strcmp(argv[1], "src") && strcmp(argv[1], "over") && strcmp(argv[1], "mask"))) {
        fprintf(stderr, "usage: pixman-replay src|over|mask output-file\n");
        return 2;
    }
    for (unsigned y = 0; y < height; ++y) {
        uint8_t *mask_row = (uint8_t *)mask_words[y];
        for (unsigned x = 0; x < stride; ++x) {
            unsigned alpha = (37 * x + 23 * y) & 255;
            unsigned red = x % (alpha + 1), green = y % (alpha + 1);
            unsigned blue = (x ^ y) % (alpha + 1);
            source[y][x] = (alpha << 24) | (red << 16) | (green << 8) | blue;
            destination[y][x] = 0xff000000u | (x << 16) | (y << 8) | (255 - x);
            if (x < mask_stride)
                mask_row[x] = (11 * x + 7 * y) & 255;
        }
    }
    pixman_image_t *src = pixman_image_create_bits(PIXMAN_a8r8g8b8, width, height, source[0], stride * 4);
    pixman_image_t *dst = pixman_image_create_bits(PIXMAN_a8r8g8b8, width, height, destination[0], stride * 4);
    pixman_image_t *mask = pixman_image_create_bits(PIXMAN_a8, width, height, mask_words[0], mask_stride);
    if (!src || !dst || !mask)
        return 1;
    pixman_box32_t boxes[] = {{1, 0, 188, 39}, {8, 39, 86, 93}, {97, 43, 185, 121}};
    pixman_region32_t clip;
    if (!pixman_region32_init_rects(&clip, boxes, sizeof(boxes) / sizeof(boxes[0])) ||
        !pixman_image_set_clip_region32(dst, &clip))
        return 1;
    pixman_region32_fini(&clip);
    FILE *out = fopen(argv[2], "wb");
    if (!out)
        return 1;
    pixman_op_t op = !strcmp(argv[1], "src") ? PIXMAN_OP_SRC : PIXMAN_OP_OVER;
    pixman_image_t *coverage = !strcmp(argv[1], "mask") ? mask : NULL;
    for (int step = 0; step < 24; ++step) {
        // Vary alignment, row length and clipping. Include row padding in each snapshot.
        int x = (7 * step) % 31, y = (5 * step) % 13;
        pixman_image_composite32(op, src, coverage, dst, step % 4, step % 5, 2, 1,
                                 x, y, width - x - step % 8, height - y);
        if (fwrite(destination, 1, sizeof(destination), out) != sizeof(destination))
            return 1;
    }
    pixman_image_unref(mask);
    pixman_image_unref(src);
    pixman_image_unref(dst);
    return fclose(out) != 0;
}
