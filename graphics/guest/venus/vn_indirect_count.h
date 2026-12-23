/* SPDX-License-Identifier: MIT */
#ifndef VN_INDIRECT_COUNT_H
#define VN_INDIRECT_COUNT_H

#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan.h>

enum { VN_INDIRECT_COUNT_BATCH_SIZE = 64 };

static inline VkBufferCopy
vn_indirect_count_copy(VkDeviceSize source_offset, VkDeviceSize feedback_offset)
{
   return (VkBufferCopy) {
      .srcOffset = source_offset,
      .dstOffset = feedback_offset,
      .size = sizeof(uint32_t),
   };
}

/* The transfer must be visible to the host and its submission complete. */
static inline uint32_t
vn_indirect_count_read(const void *word, uint32_t max_draw_count)
{
   uint32_t count;
   memcpy(&count, word, sizeof(count));
   return count < max_draw_count ? count : max_draw_count;
}

struct vn_indirect_draw_layout {
   VkDeviceSize offset, stride, command_size;
};

struct vn_indirect_copy_batch {
   uint32_t draw_count, region_count;
};

/* The original argument range has already been bounds checked. The
 * destination holds up to capacity packed commands. The copy list holds
 * capacity regions, or just one if the source is already packed.
 */
static inline struct vn_indirect_copy_batch
vn_indirect_draw_copy_batch(const struct vn_indirect_draw_layout *layout,
                            uint32_t active_draws, uint32_t first, uint32_t capacity,
                            VkDeviceSize destination, VkBufferCopy *copies)
{
   if (first >= active_draws || !capacity)
      return (struct vn_indirect_copy_batch){ 0 };

   const uint32_t remaining = active_draws - first;
   const uint32_t draws = remaining < capacity ? remaining : capacity;
   const VkDeviceSize source = layout->offset + first * layout->stride;
   if (draws == 1 || layout->stride == layout->command_size) {
      copies[0] = (VkBufferCopy){ source, destination, draws * layout->command_size };
      return (struct vn_indirect_copy_batch){ .draw_count = draws, .region_count = 1 };
   }
   for (uint32_t i = 0; i < draws; i++) {
      copies[i] = (VkBufferCopy) {
         .srcOffset = source + i * layout->stride,
         .dstOffset = destination + i * layout->command_size,
         .size = layout->command_size,
      };
   }
   return (struct vn_indirect_copy_batch){ .draw_count = draws, .region_count = draws };
}

#endif
