/* SPDX-License-Identifier: MIT */
#ifndef VN_RGBA4_H
#define VN_RGBA4_H

#include "vn_common.h"
#include "vn_physical_device.h"

#define VN_RGBA4_FORMAT VK_FORMAT_A4R4G4B4_UNORM_PACK16
#define VN_RGBA4_BACKING VK_FORMAT_B4G4R4A4_UNORM_PACK16

#define VN_RGBA4_FEATURES (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | \
                          VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | \
                          VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)

static inline bool
vn_rgba4_emulates(const struct vn_physical_device *physical_dev, VkFormat format)
{
   return physical_dev->rgba4_alias && format == VN_RGBA4_FORMAT;
}

static inline bool
vn_rgba4_supports_image(VkImageTiling tiling, VkImageCreateFlags flags,
                       VkImageUsageFlags usage, const void *next)
{
   const VkImageCreateFlags supported_flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
   const VkImageUsageFlags supported_usage = VK_IMAGE_USAGE_SAMPLED_BIT |
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   return tiling == VK_IMAGE_TILING_OPTIMAL && !(flags & ~supported_flags) &&
          !(usage & ~supported_usage) && !next;
}

static inline VkComponentMapping
vn_rgba4_swizzle(VkComponentMapping view)
{
   /* The backing interprets the same packed word as (G, R, A, B). */
   static const VkComponentSwizzle backing[] = {
      VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R,
      VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_B,
   };
   const VkComponentSwizzle components[] = {view.r, view.g, view.b, view.a};
   VkComponentSwizzle mapped[4];
   for (unsigned i = 0; i < ARRAY_SIZE(components); i++) {
      const VkComponentSwizzle swizzle = components[i];
      if (swizzle == VK_COMPONENT_SWIZZLE_IDENTITY)
         mapped[i] = backing[i];
      else if (swizzle >= VK_COMPONENT_SWIZZLE_R && swizzle <= VK_COMPONENT_SWIZZLE_A)
         mapped[i] = backing[swizzle - VK_COMPONENT_SWIZZLE_R];
      else
         mapped[i] = swizzle;
   }
   return (VkComponentMapping){mapped[0], mapped[1], mapped[2], mapped[3]};
}

#endif
