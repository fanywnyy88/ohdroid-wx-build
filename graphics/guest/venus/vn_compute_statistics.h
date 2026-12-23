/* SPDX-License-Identifier: MIT */
#ifndef VN_COMPUTE_STATISTICS_H
#define VN_COMPUTE_STATISTICS_H

#include <vulkan/vulkan.h>

uint32_t vn_compute_local_invocations(const uint32_t *code, size_t size,
                                      const char *entry, const VkSpecializationInfo *spec);
uint32_t vn_geometry_invocations(const uint32_t *code, size_t size, const char *entry);

#endif
