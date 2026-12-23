// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <native_buffer/native_buffer.h>

#ifdef __cplusplus
extern "C" {
#endif

bool uml_native_buffer_probe_exchange(OH_NativeBuffer *native, void *alias);
int uml_vulkan_native_buffer_check(void);

struct uml_prime_texture_probe;
struct uml_prime_texture_probe *uml_prime_texture_probe_create(OH_NativeBuffer *source, uint64_t bytes,
    uint32_t width, uint32_t height, uint32_t stride, OH_NativeBuffer **image);
bool uml_prime_texture_probe_copy(struct uml_prime_texture_probe *probe, int producer, int reader, int *ready);
void uml_prime_texture_probe_destroy(struct uml_prime_texture_probe *probe);

#ifdef __cplusplus
}
#endif
