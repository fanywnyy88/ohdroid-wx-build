/* SPDX-License-Identifier: MIT */
#ifndef VN_BCN_H
#define VN_BCN_H

#include "vn_common.h"

struct vn_bcn_image;
struct vn_bcn_pipeline;
struct vn_bcn_scratch;
struct vn_command_buffer;
struct vn_device;
struct vn_physical_device;

struct vn_bcn_format_list {
   VkImageFormatListCreateInfo info;
   VkFormat formats[2];
};

struct vn_bcn_cmd {
   struct vn_bcn_scratch *scratch;
   void *state;
   size_t state_size;
   size_t state_capacity;
   bool internal;
   bool dirty;
};

bool
vn_bcn_emulates_format(const struct vn_physical_device *physical_dev,
                       VkFormat format);

bool
vn_bcn_supports_image(VkImageType type,
                      VkImageTiling tiling,
                      VkImageCreateFlags flags,
                      VkImageUsageFlags usage);

bool
vn_bcn_decodes(const struct vn_physical_device *physical_dev);

VkFormat
vn_bcn_host_format(VkFormat format);

bool
vn_bcn_translate_format_list(VkFormat format,
                             const void *pnext,
                             struct vn_bcn_format_list *host);

VkResult
vn_bcn_pipeline_init(struct vn_device *dev);

void
vn_bcn_pipeline_fini(struct vn_device *dev);

void
vn_bcn_cmd_reset(struct vn_command_buffer *cmd);

void
vn_bcn_save_state(struct vn_command_buffer *cmd, const void *packet, size_t size);

void
vn_bcn_restore_state(struct vn_command_buffer *cmd);

VkResult
vn_bcn_image_create(struct vn_device *dev,
                    const VkImageCreateInfo *info,
                    const VkAllocationCallbacks *alloc,
                    struct vn_bcn_image **out);

void
vn_bcn_image_destroy(struct vn_device *dev,
                     const VkAllocationCallbacks *alloc,
                     struct vn_bcn_image *image);

void
vn_bcn_copy_buffer_image(VkCommandBuffer cmd,
                         VkBuffer buffer,
                         const struct vn_bcn_image *image,
                         const VkBufferImageCopy *region,
                         bool upload);

void
vn_bcn_copy_image(VkCommandBuffer cmd,
                  const struct vn_bcn_image *src,
                  const struct vn_bcn_image *dst,
                  const VkImageCopy *region);

void
vn_bcn_decode(VkCommandBuffer cmd,
              VkImage image,
              const struct vn_bcn_image *blocks,
              VkImageLayout layout,
              VkImageSubresourceLayers layers,
              VkOffset3D offset,
              VkExtent3D extent);

#endif
