/* SPDX-License-Identifier: MIT */
#ifndef VN_TESS_ISOLINE_H
#define VN_TESS_ISOLINE_H

#include <stdbool.h>
#include <vulkan/vulkan_core.h>

enum vn_tess_isoline_domain {
   VN_TESS_ISOLINE_DECLARED,
   VN_TESS_ISOLINE_UNSPECIFIED,
   VN_TESS_ISOLINE_PAIRED,
};

/* A single-entry evaluation module explicitly declares Isolines. */
bool vn_tess_isoline_evaluation(const VkShaderModuleCreateInfo *source);

/*
 * Removes a dead TessLevelInner output from a single-entry control shader.
 * UNSPECIFIED prepares a variant for a control module without a domain mode.
 * PAIRED accepts that form or an explicit Isolines mode once the evaluation
 * stage confirms the domain. VK_SUCCESS returns an owned pCode.
 */
VkResult vn_tess_isoline_lower(const VkShaderModuleCreateInfo *source,
                              enum vn_tess_isoline_domain domain,
                              VkShaderModuleCreateInfo *lowered);

#endif
