/* SPDX-License-Identifier: MIT */
#ifndef VN_LOGIC_OP_H
#define VN_LOGIC_OP_H

#include <stddef.h>
#include <vulkan/vulkan.h>

VkResult vn_logic_op_lower(const VkShaderModuleCreateInfo *code,
                           const char *entry, VkFormat format, VkLogicOp op,
                           VkShaderModuleCreateInfo *lowered);

#endif
