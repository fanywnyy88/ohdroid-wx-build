/* SPDX-License-Identifier: MIT */
#ifndef VN_BLEND_H
#define VN_BLEND_H

#include "vn_common.h"

bool vn_blend_uses_source_one(const VkPipelineColorBlendAttachmentState *state);

VkResult vn_blend_lower_fragment(const uint32_t *words, size_t word_count,
                                const char *entry_name,
                                const VkPipelineColorBlendAttachmentState *blend,
                                bool unorm, bool tile_read,
                                VkShaderModuleCreateInfo *lowered);

#endif
