// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "../gpu-probe/kms_scanout.h"

#include <vulkan/vulkan.h>

#include <drm_fourcc.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <virtgpu_drm.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static void check(VkResult result, const char *step)
{
    if (result != VK_SUCCESS) {
        fprintf(stderr, "UML_VENUS_GUEST_ERROR stage=%s result=%d\n", step, result);
        exit(EXIT_FAILURE);
    }
}

static void require(int condition, const char *step)
{
    if (!condition) {
        fprintf(stderr, "UML_VENUS_GUEST_ERROR stage=%s\n", step);
        exit(EXIT_FAILURE);
    }
}

static uint32_t queue_family(VkPhysicalDevice physical)
{
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    VkQueueFamilyProperties *properties = calloc(count, sizeof(*properties));
    require(count && properties, "queue-families");
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, properties);
    uint32_t family = 0;
    while (family < count && !(properties[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++family;
    free(properties);
    require(family < count, "graphics-queue");
    return family;
}

enum { TransferSize = 16384, Tile = 16 };

struct buffer {
    VkBuffer handle;
    VkDeviceMemory memory;
    uint32_t *data;
};

static struct buffer make_buffer(VkPhysicalDevice physical, VkDevice dev)
{
    struct buffer buffer = {0};
    VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = TransferSize,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    check(vkCreateBuffer(dev, &info, NULL, &buffer.handle), "create-buffer");
    VkMemoryRequirements requirements;
    VkPhysicalDeviceMemoryProperties properties;
    vkGetBufferMemoryRequirements(dev, buffer.handle, &requirements);
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t memory = 0;
    while (memory < properties.memoryTypeCount && (!(requirements.memoryTypeBits & (1u << memory)) ||
        (properties.memoryTypes[memory].propertyFlags & flags) != flags))
        ++memory;
    require(memory < properties.memoryTypeCount, "host-visible-memory-type");
    VkMemoryAllocateInfo allocation = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = memory};
    check(vkAllocateMemory(dev, &allocation, NULL, &buffer.memory), "allocate-memory");
    check(vkBindBufferMemory(dev, buffer.handle, buffer.memory, 0), "bind-buffer");
    void *data = NULL;
    check(vkMapMemory(dev, buffer.memory, 0, VK_WHOLE_SIZE, 0, &data), "map-buffer");
    buffer.data = data;
    return buffer;
}

static void destroy_buffer(VkDevice dev, struct buffer buffer)
{
    vkUnmapMemory(dev, buffer.memory);
    vkDestroyBuffer(dev, buffer.handle, NULL);
    vkFreeMemory(dev, buffer.memory, NULL);
}

static void render_image(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
    VkCommandPool pool, VkFence fence, struct buffer dst, uint8_t pixels[Tile][Tile][4])
{
    const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    const VkImageCreateInfo image_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {Tile, Tile, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImage image;
    check(vkCreateImage(dev, &image_info, NULL, &image), "create-image");
    VkMemoryRequirements img_req;
    VkPhysicalDeviceMemoryProperties properties;
    vkGetImageMemoryRequirements(dev, image, &img_req);
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    uint32_t index = 0;
    while (index < properties.memoryTypeCount && (!(img_req.memoryTypeBits & (1u << index)) ||
        !(properties.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
        ++index;
    require(index < properties.memoryTypeCount, "image-memory-type");
    const VkMemoryAllocateInfo img_alloc = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = img_req.size, .memoryTypeIndex = index};
    VkDeviceMemory img_mem;
    check(vkAllocateMemory(dev, &img_alloc, NULL, &img_mem), "allocate-image");
    check(vkBindImageMemory(dev, image, img_mem, 0), "bind-image");

    const VkImageViewCreateInfo view_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    check(vkCreateImageView(dev, &view_info, NULL, &view), "create-view");
    const VkAttachmentDescription attachment = {.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    const VkAttachmentReference color = {.attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &color};
    const VkSubpassDependency output = {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
    const VkRenderPassCreateInfo pass_info = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment, .subpassCount = 1, .pSubpasses = &subpass,
        .dependencyCount = 1, .pDependencies = &output};
    VkRenderPass pass;
    check(vkCreateRenderPass(dev, &pass_info, NULL, &pass), "create-render-pass");
    const VkFramebufferCreateInfo frame_info = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = pass, .attachmentCount = 1, .pAttachments = &view,
        .width = Tile, .height = Tile, .layers = 1};
    VkFramebuffer frame;
    check(vkCreateFramebuffer(dev, &frame_info, NULL, &frame), "create-framebuffer");

    VkCommandBuffer cmd;
    const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    check(vkAllocateCommandBuffers(dev, &commands, &cmd), "allocate-render-commands");
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(cmd, &begin), "begin-render-commands");
    const VkRenderPassBeginInfo pass_begin = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = frame, .renderArea = {{0, 0}, {Tile, Tile}}};
    vkCmdBeginRenderPass(cmd, &pass_begin, VK_SUBPASS_CONTENTS_INLINE);
    const uint8_t colors[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 255},
                                  {0, 0, 255, 255}, {255, 255, 255, 255}};
    for (unsigned col = 0; col < 4; ++col) {
        VkClearAttachment clear = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT};
        for (unsigned channel = 0; channel < 4; ++channel)
            clear.clearValue.color.float32[channel] = colors[col][channel] / 255.0f;
        const VkClearRect stripe = {.rect = {{col * Tile / 4, 0}, {Tile / 4, Tile}}, .layerCount = 1};
        vkCmdClearAttachments(cmd, 1, &clear, 1, &stripe);
    }
    vkCmdEndRenderPass(cmd);
    const VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {Tile, Tile, 1}};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.handle, 1, &copy);
    const VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &barrier, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "end-render-commands");
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
        .pCommandBuffers = &cmd};
    check(vkQueueSubmit(queue, 1, &submit, fence), "submit-render");
    check(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_C(5000000000)), "wait-render-fence");

    memcpy(pixels, dst.data, Tile * Tile * 4);
    for (unsigned y = 0; y < Tile; ++y) {
        for (unsigned x = 0; x < Tile; ++x)
            require(!memcmp(pixels[y][x], colors[x * 4 / Tile], 4), "rendered-pixel");
    }
    vkFreeCommandBuffers(dev, pool, 1, &cmd);
    vkDestroyFramebuffer(dev, frame, NULL);
    vkDestroyRenderPass(dev, pass, NULL);
    vkDestroyImageView(dev, view, NULL);
    vkDestroyImage(dev, image, NULL);
    vkFreeMemory(dev, img_mem, NULL);
    puts("UML_VENUS_GUEST_RENDER_FENCE_PIXELS=pass");
}

static void check_prime_format(VkPhysicalDevice physical, VkFormat format, VkImageUsageFlags usage,
    bool importing)
{
    VkDrmFormatModifierPropertiesEXT linear = {0};
    VkDrmFormatModifierPropertiesListEXT mods = {
        .sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT,
        .drmFormatModifierCount = 1, .pDrmFormatModifierProperties = &linear};
    VkFormatProperties2 properties = {.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &mods};
    vkGetPhysicalDeviceFormatProperties2(physical, format, &properties);
    require(mods.drmFormatModifierCount == 1 && linear.drmFormatModifier == 0 &&
        linear.drmFormatModifierPlaneCount == 1, "prime-linear-modifier");

    VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifier = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    const VkPhysicalDeviceExternalImageFormatInfo external = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, .pNext = &modifier,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkPhysicalDeviceImageFormatInfo2 query = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .pNext = &external, .format = format, .type = VK_IMAGE_TYPE_2D,
        .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, .usage = usage};
    VkExternalImageFormatProperties io = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 result = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &io};
    check(vkGetPhysicalDeviceImageFormatProperties2(physical, &query, &result), "prime-format-properties");
    const VkExternalMemoryFeatureFlags expected = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
        VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT |
        (importing ? VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT : 0);
    require((io.externalMemoryProperties.externalMemoryFeatures & expected) == expected &&
        (io.externalMemoryProperties.compatibleHandleTypes & VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT),
        "prime-external-capability");

    modifier.drmFormatModifier = UINT64_MAX;
    require(vkGetPhysicalDeviceImageFormatProperties2(physical, &query, &result) == VK_ERROR_FORMAT_NOT_SUPPORTED,
        "prime-reject-unsupported-modifier");
}

struct prime_image {
    int card;
    uint32_t handle;
    uint32_t resource;
};

static int export_prime_fd(VkDevice dev, VkImage image, VkDeviceMemory memory)
{
    PFN_vkGetImageDrmFormatModifierPropertiesEXT get_modifier = (PFN_vkGetImageDrmFormatModifierPropertiesEXT)
        vkGetDeviceProcAddr(dev, "vkGetImageDrmFormatModifierPropertiesEXT");
    PFN_vkGetMemoryFdKHR get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR");
    require(get_modifier && get_fd, "prime-entry-points");
    VkImageDrmFormatModifierPropertiesEXT modifier = {.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
    check(get_modifier(dev, image, &modifier), "prime-image-modifier");
    require(modifier.drmFormatModifier == 0, "prime-image-linear");

    const VkMemoryGetFdInfoKHR export = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = memory,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    int fd = -1;
    check(get_fd(dev, &export, &fd), "prime-vulkan-export");
    require(fd >= 0, "prime-export-fd");
    return fd;
}

static struct prime_image export_prime_image(VkDevice dev, VkImage image, VkDeviceMemory memory,
    uint64_t bytes, int card)
{
    const int fd = export_prime_fd(dev, image, memory);
    if (card < 0)
        card = kms_open_card();
    require(card >= 0, "prime-open-card");
    uint32_t handle = 0;
    require(drmPrimeFDToHandle(card, fd, &handle) == 0 && handle, "prime-import-kms");
    struct drm_virtgpu_resource_info info = {.bo_handle = handle};
    require(drmIoctl(card, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &info) == 0 &&
        info.res_handle && info.size == bytes,
        "prime-import-resource");
    printf("UML_VENUS_NATIVE_IMAGE_PRIME=pass resource=%u size=%u\n", info.res_handle, info.size);
    close(fd);
    return (struct prime_image){card, handle, info.res_handle};
}

enum { NativeWidth = 640, NativeHeight = 480 };
static const VkExtent2D native_extent = {NativeWidth, NativeHeight};

struct native_image {
    VkImage image;
    VkDeviceMemory memory;
    VkDeviceSize bytes;
    uint32_t pitch;
};

static struct native_image create_native_image(VkPhysicalDevice physical, VkDevice dev, VkFormat format, bool prime,
    VkExtent2D extent)
{
    const uint64_t linear = 0;
    const VkImageDrmFormatModifierListCreateInfoEXT modifier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
        .drmFormatModifierCount = 1, .pDrmFormatModifiers = &linear};
    const VkExternalMemoryImageCreateInfo external = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .pNext = &modifier, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = prime ? &external : NULL,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {extent.width, extent.height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = prime ? VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT : VK_IMAGE_TILING_LINEAR,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    if (prime)
        check_prime_format(physical, format, info.usage, false);
    VkImage image;
    check(vkCreateImage(dev, &info, NULL, &image), "native-image-create-image");
    const VkImageMemoryRequirementsInfo2 query = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
        .image = image};
    VkMemoryDedicatedRequirements required = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 requirements = {.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &required};
    vkGetImageMemoryRequirements2(dev, &query, &requirements);
    require(required.requiresDedicatedAllocation, "native-image-dedicated-requirement");
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    const VkMemoryPropertyFlags device_local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t type = 0;
    while (type < properties.memoryTypeCount &&
        (!(requirements.memoryRequirements.memoryTypeBits & (1u << type)) ||
         !(properties.memoryTypes[type].propertyFlags & device_local)))
        ++type;
    require(type < properties.memoryTypeCount, "native-image-memory-type");

    const VkExportMemoryAllocateInfo export = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .pNext = prime ? &export : NULL, .image = image};
    const VkMemoryAllocateInfo allocation = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dedicated,
        .allocationSize = requirements.memoryRequirements.size, .memoryTypeIndex = type};
    VkDeviceMemory memory;
    check(vkAllocateMemory(dev, &allocation, NULL, &memory), "native-image-allocate-image");
    check(vkBindImageMemory(dev, image, memory, 0), "native-image-bind-image");
    const VkImageSubresource subresource = {prime ? VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout layout;
    vkGetImageSubresourceLayout(dev, image, &subresource, &layout);
    require(layout.offset == 0 && layout.rowPitch == extent.width * 4 &&
        layout.rowPitch * extent.height <= layout.size && layout.size <= allocation.allocationSize,
        "native-image-layout");
    printf("UML_VENUS_NATIVE_IMAGE_LAYOUT format=%u memory_flags=0x%x pitch=%llu size=%llu allocation=%llu\n",
        (unsigned)format, properties.memoryTypes[type].propertyFlags,
        (unsigned long long)layout.rowPitch, (unsigned long long)layout.size,
        (unsigned long long)allocation.allocationSize);
    return (struct native_image){image, memory, allocation.allocationSize, (uint32_t)layout.rowPitch};
}

static uint32_t add_native_framebuffer(struct prime_image shared, uint32_t pitch, VkExtent2D extent)
{
    uint32_t framebuffer = 0;
    const uint32_t handles[4] = {shared.handle}, pitches[4] = {pitch}, offsets[4] = {0};
    require(!drmModeAddFB2(shared.card, extent.width, extent.height, DRM_FORMAT_ARGB8888,
        handles, pitches, offsets, &framebuffer, 0), "prime-add-fb");
    return framebuffer;
}

struct shared_image {
    uint64_t bytes;
    uint32_t pitch;
    VkFormat format;
    uint32_t pixel;
};

static int transfer_image_fd(int socket, struct shared_image *image, int fd)
{
    union {
        struct cmsghdr align;
        char room[CMSG_SPACE(sizeof(int))];
    } control = {0};
    struct iovec data = {.iov_base = image, .iov_len = sizeof(*image)};
    struct msghdr message = {.msg_iov = &data, .msg_iovlen = 1,
        .msg_control = control.room, .msg_controllen = sizeof(control.room)};
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    if (fd >= 0) {
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(header), &fd, sizeof(fd));
        require(sendmsg(socket, &message, MSG_NOSIGNAL) == (ssize_t)sizeof(*image), "share-send");
    } else {
        require(recvmsg(socket, &message, MSG_CMSG_CLOEXEC) == (ssize_t)sizeof(*image) &&
            !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)), "share-receive");
        header = CMSG_FIRSTHDR(&message);
        require(header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS &&
            header->cmsg_len == CMSG_LEN(sizeof(int)), "share-receive-fd");
        memcpy(&fd, CMSG_DATA(header), sizeof(fd));
    }
    return fd;
}

static int render_native_image(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
    uint32_t family, VkCommandPool pool, VkFence fence, struct buffer readback, VkFormat format,
    bool prime, int share)
{
    const struct native_image native = create_native_image(physical, dev, format, prime, native_extent);
    const VkImage image = native.image;
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkClearColorValue colors[] = {{{0, 1, 0, 1}}, {{0, 0, 1, 1}}, {{1, 1, 1, 1}}, {{1, 0, 0, 1}}};
    const uint32_t bgra[] = {0xff00ff00u, 0xff0000ffu, 0xffffffffu, 0xffff0000u};
    const uint32_t rgba[] = {0xff00ff00u, 0xffff0000u, 0xffffffffu, 0xff0000ffu};
    for (unsigned index = 0; index < sizeof(colors) / sizeof(colors[0]); ++index) {
        const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkCommandBuffer cmd;
        check(vkAllocateCommandBuffers(dev, &commands, &cmd), "native-image-commands");
        const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(vkBeginCommandBuffer(cmd, &begin), "native-image-begin");
        const VkImageMemoryBarrier write = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image, .subresourceRange = range};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, NULL, 0, NULL, 1, &write);
        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &colors[index], 1, &range);
        const VkImageMemoryBarrier readable = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image, .subresourceRange = range};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, NULL, 0, NULL, 1, &readable);
        const VkBufferImageCopy copy[] = {
            {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {1, 1, 1}},
            {.bufferOffset = 4, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
             .imageOffset = {NativeWidth - 1, NativeHeight - 1, 0}, .imageExtent = {1, 1, 1}},
        };
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, readback.handle, 2, copy);
        const VkMemoryBarrier read = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &read, 0, NULL, 0, NULL);
        if (prime && index + 1 == sizeof(colors) / sizeof(colors[0])) {
            const VkImageMemoryBarrier release = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = family, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
                .image = image, .subresourceRange = range};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                0, 0, NULL, 0, NULL, 1, &release);
        }
        check(vkEndCommandBuffer(cmd), "native-image-end");
        const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
            .pCommandBuffers = &cmd};
        check(vkQueueSubmit(queue, 1, &submit, fence), "native-image-submit");
        check(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_C(5000000000)), "native-image-wait");
        const uint32_t expect = (format == VK_FORMAT_B8G8R8A8_UNORM ? bgra : rgba)[index];
        require(readback.data[0] == expect && readback.data[1] == expect, "native-image-pixel");
        check(vkResetFences(dev, 1, &fence), "native-image-reset-fence");
        vkFreeCommandBuffers(dev, pool, 1, &cmd);
    }
    struct prime_image shared = {.card = -1};
    int fd = -1;
    if (share >= 0)
        fd = export_prime_fd(dev, image, native.memory);
    else if (prime)
        shared = export_prime_image(dev, image, native.memory, native.bytes, -1);
    vkDestroyImage(dev, image, NULL);
    vkFreeMemory(dev, native.memory, NULL);
    printf("UML_VENUS_NATIVE_IMAGE_RENDER=pass format=%u frames=4\n", (unsigned)format);

    if (fd >= 0) {
        check(vkDeviceWaitIdle(dev), "share-producer-idle");
        struct shared_image description = {native.bytes, native.pitch, format,
            format == VK_FORMAT_B8G8R8A8_UNORM ? bgra[3] : rgba[3]};
        transfer_image_fd(share, &description, fd);
        close(fd);
    }

    if (shared.card >= 0) {
        check(vkDeviceWaitIdle(dev), "prime-producer-idle");
        struct drm_virtgpu_resource_info info = {.bo_handle = shared.handle};
        require(drmIoctl(shared.card, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &info) == 0 &&
            info.res_handle == shared.resource && info.size == native.bytes, "prime-import-retained");
        if (format == VK_FORMAT_B8G8R8A8_UNORM) {
            const uint32_t framebuffer = add_native_framebuffer(shared, native.pitch, native_extent);
            kms_modeset_framebuffer(shared.card, framebuffer, NativeWidth, NativeHeight);
            printf("UML_VENUS_NATIVE_IMAGE_KMS=pass resource=%u\n", shared.resource);
            return shared.card;
        }
        close(shared.card);
    }
    return -1;
}

static void read_shared_image(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
    uint32_t family, VkCommandPool pool, VkFence fence, struct buffer readback, int socket)
{
    struct shared_image source = {0};
    const int fd = transfer_image_fd(socket, &source, -1);
    require(source.pitch == NativeWidth * 4 && source.bytes >= (uint64_t)source.pitch * NativeHeight,
        "share-received-layout");
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    check_prime_format(physical, source.format, usage, true);

    PFN_vkGetMemoryFdPropertiesKHR get_fd_properties = (PFN_vkGetMemoryFdPropertiesKHR)
        vkGetDeviceProcAddr(dev, "vkGetMemoryFdPropertiesKHR");
    require(get_fd_properties != NULL, "share-fd-properties-entry");
    VkMemoryFdPropertiesKHR fd_properties = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    check(get_fd_properties(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fd_properties),
        "share-fd-properties");
    const VkSubresourceLayout plane = {.rowPitch = source.pitch};
    const VkImageDrmFormatModifierExplicitCreateInfoEXT modifier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
        .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &plane};
    const VkExternalMemoryImageCreateInfo external = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .pNext = &modifier, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &external,
        .imageType = VK_IMAGE_TYPE_2D, .format = source.format, .extent = {NativeWidth, NativeHeight, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .usage = usage};
    VkImage image;
    check(vkCreateImage(dev, &info, NULL, &image), "share-create-image");
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(dev, image, &requirements);
    const uint32_t compatible = requirements.memoryTypeBits & fd_properties.memoryTypeBits;
    require(compatible && requirements.size == source.bytes, "share-compatible-memory");
    const VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .fd = fd,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .pNext = &import, .image = image};
    const VkMemoryAllocateInfo allocation = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dedicated,
        .allocationSize = source.bytes, .memoryTypeIndex = (uint32_t)__builtin_ctz(compatible)};
    VkDeviceMemory memory;
    check(vkAllocateMemory(dev, &allocation, NULL, &memory), "share-import-memory");
    check(vkBindImageMemory(dev, image, memory, 0), "share-bind");

    const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(dev, &commands, &cmd), "share-command");
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(vkBeginCommandBuffer(cmd, &begin), "share-begin");
    const VkImageMemoryBarrier acquire = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
        .dstQueueFamilyIndex = family, .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &acquire);
    const VkBufferImageCopy pixels[] = {
        {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {1, 1, 1}},
        {.bufferOffset = 4, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
         .imageOffset = {NativeWidth - 1, NativeHeight - 1, 0}, .imageExtent = {1, 1, 1}},
    };
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, readback.handle, 2, pixels);
    const VkMemoryBarrier read = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &read, 0, NULL, 0, NULL);
    check(vkEndCommandBuffer(cmd), "share-end");
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
        .pCommandBuffers = &cmd};
    check(vkQueueSubmit(queue, 1, &submit, fence), "share-submit");
    check(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_C(5000000000)), "share-read-fence");
    require(readback.data[0] == source.pixel && readback.data[1] == source.pixel, "share-compare-pixels");
    check(vkResetFences(dev, 1, &fence), "share-reset-fence");
    vkFreeCommandBuffers(dev, pool, 1, &cmd);
    vkDestroyImage(dev, image, NULL);
    vkFreeMemory(dev, memory, NULL);
    printf("UML_VENUS_PRIME_SHARE=pass consumer=%ld format=%u pixel=%08x bits=0x%x\n",
        (long)getpid(), (unsigned)source.format, source.pixel, fd_properties.memoryTypeBits);
}

enum { FlipCount = 120, MaxFlipBuffers = 3 };

struct flip_buffers {
    struct native_image images[MaxFlipBuffers];
    uint32_t framebuffers[MaxFlipBuffers];
    unsigned count;
};

static struct flip_buffers make_flip_buffers(VkPhysicalDevice physical, VkDevice dev, int card, VkExtent2D extent,
    unsigned count)
{
    struct flip_buffers buffers = {.count = count};
    for (unsigned i = 0; i < count; ++i) {
        buffers.images[i] = create_native_image(physical, dev, VK_FORMAT_B8G8R8A8_UNORM, true, extent);
        const struct native_image *image = &buffers.images[i];
        const struct prime_image shared = export_prime_image(dev, image->image, image->memory, image->bytes, card);
        buffers.framebuffers[i] = add_native_framebuffer(shared, image->pitch, extent);
        struct drm_gem_close close_handle = {.handle = shared.handle};
        require(!drmIoctl(card, DRM_IOCTL_GEM_CLOSE, &close_handle), "flips-close-handle");
    }
    return buffers;
}

static void record_flip(VkCommandBuffer cmd, VkImage image, uint32_t family, unsigned color, bool reused)
{
    const VkClearColorValue colors[] = {{{1, 0, 0, 1}}, {{0, 1, 0, 1}}, {{0, 0, 1, 1}}, {{1, 0, 1, 1}}};
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(vkBeginCommandBuffer(cmd, &begin), "flips-begin");
    const VkImageMemoryBarrier acquire = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = reused ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = reused ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = reused ? family : VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = range};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &acquire);
    vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &colors[color % 4], 1, &range);
    const VkImageMemoryBarrier release = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = family, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
        .image = image, .subresourceRange = range};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, NULL, 0, NULL, 1, &release);
    check(vkEndCommandBuffer(cmd), "flips-end");
}

static struct kms_flip start_flip(int card, uint32_t framebuffer, VkExtent2D extent)
{
    kms_modeset_framebuffer(card, framebuffer, extent.width, extent.height);
    return kms_find_active_flip(card, framebuffer);
}

static void submit_and_wait(VkDevice dev, VkQueue queue, VkCommandBuffer cmd, VkFence fence)
{
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
        .pCommandBuffers = &cmd};
    check(vkQueueSubmit(queue, 1, &submit, fence), "flips-submit");
    check(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_C(5000000000)), "flips-render-fence");
    check(vkResetFences(dev, 1, &fence), "flips-reset-fence");
}

static struct flip_buffers render_native_flips(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
    uint32_t family, VkCommandPool pool, VkFence fence, int card, VkExtent2D extent, unsigned color_offset)
{
    const struct flip_buffers buffers = make_flip_buffers(physical, dev, card, extent, 2);
    const char *color_names[] = {"red", "green", "blue", "magenta"};
    const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(dev, &commands, &cmd), "flips-allocate-command");
    struct timespec start, stop;
    require(!clock_gettime(CLOCK_MONOTONIC, &start), "flips-start-time");
    record_flip(cmd, buffers.images[0].image, family, color_offset, false);
    submit_and_wait(dev, queue, cmd, fence);
    const struct kms_flip flip = start_flip(card, buffers.framebuffers[0], extent);
    for (unsigned frame = 1; frame < FlipCount; ++frame) {
        const unsigned slot = frame % buffers.count;
        record_flip(cmd, buffers.images[slot].image, family, frame + color_offset, frame >= buffers.count);
        submit_and_wait(dev, queue, cmd, fence);
        kms_wait_flip(kms_commit_flip(flip, buffers.framebuffers[slot], -1));
    }
    require(!clock_gettime(CLOCK_MONOTONIC, &stop), "flips-stop-time");
    const long elapsed_ms = (stop.tv_sec - start.tv_sec) * 1000 + (stop.tv_nsec - start.tv_nsec) / 1000000;
    printf("UML_VENUS_NATIVE_IMAGE_FLIPS=pass frames=%u out_fences=%u duration_ms=%ld final=%s size=%ux%u\n",
        FlipCount, FlipCount - 1, elapsed_ms, color_names[(FlipCount - 1 + color_offset) % 4],
        extent.width, extent.height);
    vkFreeCommandBuffers(dev, pool, 1, &cmd);
    return buffers;
}

static void destroy_flip_images(VkDevice dev, const struct flip_buffers *buffers)
{
    for (unsigned i = 0; i < buffers->count; ++i) {
        vkDestroyImage(dev, buffers->images[i].image, NULL);
        vkFreeMemory(dev, buffers->images[i].memory, NULL);
    }
}

static int run_native_flips(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
    uint32_t family, VkCommandPool pool, VkFence fence, bool switch_mode)
{
    int card = kms_open_card();
    require(card >= 0, "flips-open-card");
    require(!drmSetClientCap(card, DRM_CLIENT_CAP_ATOMIC, 1), "flips-enable-atomic");
    struct flip_buffers buffers = render_native_flips(physical, dev, queue, family, pool, fence,
        card, native_extent, 0);
    if (switch_mode) {
        const VkExtent2D modes[] = {{1280, 720}, native_extent};
        puts("UML_VENUS_MODE_SETTLED=640x480 phase=1");
        for (unsigned i = 0; i < sizeof(modes) / sizeof(*modes); ++i) {
            char next[8];
            require(fgets(next, sizeof(next), stdin) && !strcmp(next, "n\n"), "flips-next-mode");
            const VkExtent2D extent = modes[i];
            const struct flip_buffers previous = buffers;
            buffers = render_native_flips(physical, dev, queue, family, pool, fence, card, extent, i + 1);
            for (unsigned slot = 0; slot < 2; ++slot)
                require(!drmModeRmFB(card, previous.framebuffers[slot]), "flips-remove-old-fb");
            destroy_flip_images(dev, &previous);
            printf("UML_VENUS_MODE_SETTLED=%ux%u phase=%u\n", extent.width, extent.height, i + 2);
        }
    }
    destroy_flip_images(dev, &buffers);
    return card;
}

static void submit_gated_flip(VkQueue queue, VkCommandBuffer cmd, VkFence fence, VkSemaphore gate, uint64_t value)
{
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    const VkTimelineSemaphoreSubmitInfo timeline = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &value};
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &timeline,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &gate, .pWaitDstStageMask = &stage,
        .commandBufferCount = 1, .pCommandBuffers = &cmd};
    check(vkQueueSubmit(queue, 1, &submit, fence), "explicit-vulkan-submit");
}

static int run_explicit_flips(VkPhysicalDevice physical, VkDevice dev, VkQueue queue,
    uint32_t family, VkCommandPool pool, VkFence initial_fence)
{
    // Bound a broken export or atomic ioctl that waits for the test semaphore.
    alarm(30);
    const PFN_vkGetFenceFdKHR export_fence = (PFN_vkGetFenceFdKHR)vkGetDeviceProcAddr(dev, "vkGetFenceFdKHR");
    require(export_fence != NULL, "explicit-vulkan-export-entry");
    const int card = kms_open_card();
    require(card >= 0 && !drmSetClientCap(card, DRM_CLIENT_CAP_ATOMIC, 1), "explicit-open-atomic-card");
    const struct flip_buffers buffers = make_flip_buffers(physical, dev, card, native_extent, MaxFlipBuffers);
    VkCommandBuffer commands[MaxFlipBuffers];
    const VkCommandBufferAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = buffers.count};
    check(vkAllocateCommandBuffers(dev, &allocate, commands), "explicit-vulkan-commands");
    const VkSemaphoreTypeCreateInfo type = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    const VkSemaphoreCreateInfo semaphore_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
    VkSemaphore gate;
    check(vkCreateSemaphore(dev, &semaphore_info, NULL, &gate), "explicit-vulkan-timeline");
    const VkExportFenceCreateInfo export_info = {.sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT};
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .pNext = &export_info};
    VkFence fences[MaxFlipBuffers];
    for (unsigned slot = 0; slot < buffers.count; ++slot)
        check(vkCreateFence(dev, &fence_info, NULL, &fences[slot]), "explicit-vulkan-fence");

    record_flip(commands[0], buffers.images[0].image, family, 0, false);
    submit_and_wait(dev, queue, commands[0], initial_fence);
    const struct kms_flip flip = start_flip(card, buffers.framebuffers[0], native_extent);
    puts("UML_VENUS_EXPLICIT_KMS_READY");
    unsigned held = 0;
    unsigned peak_pending = 0;
    for (unsigned frame = 1; frame < FlipCount;) {
        const uint64_t gate_value = frame;
        unsigned batch = buffers.count - 1;
        if (batch > FlipCount - frame)
            batch = FlipCount - frame;
        int producer[MaxFlipBuffers - 1];
        for (unsigned i = 0; i < batch; ++i) {
            const unsigned index = frame + i;
            const unsigned slot = index % buffers.count;
            record_flip(commands[slot], buffers.images[slot].image, family, index, index >= buffers.count);
            submit_gated_flip(queue, commands[slot], fences[slot], gate, gate_value);
            const VkFenceGetFdInfoKHR get = {.sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR, .fence = fences[slot],
                .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT};
            check(export_fence(dev, &get, &producer[i]), "explicit-vulkan-export");
            require(producer[i] >= 0, "explicit-vulkan-pending-fd");
        }
        for (unsigned i = 0; i < batch; ++i)
            require(kms_sync_file_status(producer[i]) == 0, "explicit-producer-pending");
        if (peak_pending < batch)
            peak_pending = batch;

        for (unsigned i = 0; i < batch; ++i, ++frame) {
            const unsigned slot = frame % buffers.count;
            const int out = kms_commit_flip(flip, buffers.framebuffers[slot], producer[i]);
            if (!i) {
                struct pollfd waiting = {.fd = out, .events = POLLIN};
                require(poll(&waiting, 1, 25) == 0 && kms_sync_file_status(producer[i]) == 0,
                    "explicit-kms-holds-until-rendered");
                ++held;
                const VkSemaphoreSignalInfo signal = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
                    .semaphore = gate, .value = gate_value};
                check(vkSignalSemaphore(dev, &signal), "explicit-vulkan-release-gate");
            }
            kms_wait_flip(out);
            require(kms_sync_file_status(producer[i]) == 1, "explicit-producer-completed");
            close(producer[i]);
        }
    }
    require(peak_pending == 2 && held == 60, "explicit-batch-coverage");
    check(vkQueueWaitIdle(queue), "explicit-vulkan-retire");
    for (unsigned slot = 0; slot < buffers.count; ++slot)
        vkDestroyFence(dev, fences[slot], NULL);
    vkDestroySemaphore(dev, gate, NULL);
    vkFreeCommandBuffers(dev, pool, buffers.count, commands);
    destroy_flip_images(dev, &buffers);
    alarm(0);
    printf("UML_VENUS_EXPLICIT_KMS=pass frames=%u out_fences=%u gated=%u peak_pending=%u final=magenta\n",
        FlipCount, FlipCount - 1, held, peak_pending);
    return card;
}

int main(int argc, char **argv)
{
    const bool offscreen = argc == 2 && !strcmp(argv[1], "--offscreen");
    const int linear_image = argc == 2 && !strcmp(argv[1], "--linear-image");
    const int prime_image = argc == 2 && !strcmp(argv[1], "--prime-image");
    const int prime_flips = argc == 2 && !strcmp(argv[1], "--prime-flips");
    const int prime_modeset = argc == 2 && !strcmp(argv[1], "--prime-modeset");
    const int prime_explicit = argc == 2 && !strcmp(argv[1], "--prime-explicit");
    const int prime_share = argc == 2 && !strcmp(argv[1], "--prime-share");
    const bool prime = prime_image || prime_flips || prime_modeset || prime_explicit || prime_share;
    require(argc == 1 || offscreen || linear_image || prime, "arguments");
    setvbuf(stdout, NULL, _IOLBF, 0);
    pid_t child = -1;
    int share = -1;
    if (prime_share) {
        int pair[2];
        require(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair), "share-socket");
        child = fork();
        require(child >= 0, "share-fork");
        const unsigned index = child ? 0 : 1;
        share = pair[index];
        close(pair[1 - index]);
    }
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "UML Venus", .apiVersion = VK_API_VERSION_1_2};
    const VkInstanceCreateInfo instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app};
    VkInstance instance;
    check(vkCreateInstance(&instance_info, NULL, &instance), "create-instance");
    uint32_t count = 1;
    VkPhysicalDevice physical;
    const VkResult enumerate = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if (enumerate != VK_INCOMPLETE)
        check(enumerate, "enumerate-physical-devices");
    require(count != 0, "select-physical-device");
    VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 properties = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &driver};
    vkGetPhysicalDeviceProperties2(physical, &properties);
    printf("UML_VENUS_GUEST_DEVICE=%s driver=%s id=%d\n",
        properties.properties.deviceName, driver.driverName, driver.driverID);
    require(driver.driverID == VK_DRIVER_ID_MESA_VENUS, "venus-driver");

    const uint32_t family = queue_family(physical);
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    const char *prime_extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
        VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
        VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME, VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME};
    enum { PrimeExtensionCount = sizeof(prime_extensions) / sizeof(*prime_extensions) - 1 };
    const VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, .timelineSemaphore = VK_TRUE};
    if (prime_explicit) {
        const VkPhysicalDeviceExternalFenceInfo external = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO,
            .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT};
        VkExternalFenceProperties props = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES};
        vkGetPhysicalDeviceExternalFenceProperties(physical, &external, &props);
        require(props.externalFenceFeatures & VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT, "explicit-fence-export-support");
    }
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = prime_explicit ? &timeline : NULL,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = prime ? PrimeExtensionCount + prime_explicit : 0,
        .ppEnabledExtensionNames = prime_extensions};
    VkDevice dev;
    check(vkCreateDevice(physical, &device_info, NULL, &dev), "create-device");
    puts("UML_VENUS_GUEST_LOGICAL_DEVICE=pass");
    VkQueue queue;
    vkGetDeviceQueue(dev, family, 0, &queue);

    struct buffer src = make_buffer(physical, dev);
    struct buffer dst = make_buffer(physical, dev);
    const VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family};
    VkCommandPool pool;
    check(vkCreateCommandPool(dev, &pool_info, NULL, &pool), "create-command-pool");
    const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(dev, &commands, &cmd), "allocate-command-buffer");
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    check(vkBeginCommandBuffer(cmd, &begin), "begin-command-buffer");
    const VkBufferCopy region = {.size = TransferSize};
    vkCmdCopyBuffer(cmd, src.handle, dst.handle, 1, &region);
    check(vkEndCommandBuffer(cmd), "end-command-buffer");
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    check(vkCreateFence(dev, &fence_info, NULL, &fence), "create-fence");
    const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
        .pCommandBuffers = &cmd};
    for (uint32_t round = 1; round <= 4; ++round) {
        for (uint32_t index = 0; index < TransferSize / sizeof(*src.data); ++index) {
            src.data[index] = 0x77660000u ^ (round << 16) ^ index;
            dst.data[index] = 0;
        }
        check(vkQueueSubmit(queue, 1, &submit, fence), "submit-copy");
        check(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_C(5000000000)), "wait-copy-fence");
        for (uint32_t index = 0; index < TransferSize / sizeof(*src.data); ++index)
            require(dst.data[index] == src.data[index], "compare-copy");
        check(vkResetFences(dev, 1, &fence), "reset-fence");
    }
    puts("UML_VENUS_GUEST_BUFFER_COPY_ROUNDS=4");
    int prime_card = -1;
    if (child == 0) {
        read_shared_image(physical, dev, queue, family, pool, fence, dst, share);
        read_shared_image(physical, dev, queue, family, pool, fence, dst, share);
        close(share);
    } else if (linear_image || prime_image || prime_share) {
        prime_card = render_native_image(physical, dev, queue, family, pool, fence, dst,
            VK_FORMAT_B8G8R8A8_UNORM, prime_image || prime_share, share);
        render_native_image(physical, dev, queue, family, pool, fence, dst,
            VK_FORMAT_R8G8B8A8_UNORM, prime_image || prime_share, share);
    }
    if (child > 0) {
        close(share);
        int status;
        require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "share-consumer-exit");
        printf("UML_VENUS_PRIME_SHARE_ROUNDS=2 producer=%ld consumer=%ld\n", (long)getpid(), (long)child);
    }
    if (prime_flips || prime_modeset || child > 0)
        prime_card = run_native_flips(physical, dev, queue, family, pool, fence, prime_modeset);
    if (prime_explicit)
        prime_card = run_explicit_flips(physical, dev, queue, family, pool, fence);
    uint8_t pixels[Tile][Tile][4];
    render_image(physical, dev, queue, pool, fence, dst, pixels);
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    destroy_buffer(dev, dst);
    destroy_buffer(dev, src);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(instance, NULL);
    if (child == 0)
        return EXIT_SUCCESS;
    if (offscreen) {
        puts("UML_VENUS_GUEST_RESULT=pass");
        return EXIT_SUCCESS;
    }
    if (prime_card < 0)
        (void)kms_present_rgba(&pixels[0][0][0], Tile, Tile, false);
    puts("UML_VENUS_GUEST_SCANOUT=640x480");
    puts("UML_VENUS_GUEST_RESULT=pass");
    for (;;)
        pause();
}
