/* SPDX-License-Identifier: MIT */
#ifndef VN_XFB_STREAMS_H
#define VN_XFB_STREAMS_H

#include <stdbool.h>
#include <vulkan/vulkan_core.h>

#define VN_XFB_STREAM_BUFFER_COUNT 4
#define VN_XFB_STREAM_FIELD_COUNT 128
#define VN_XFB_SCATTER_GROUP_SIZE 64

struct vn_xfb_stream_field {
   uint32_t buffer;
   uint32_t source_word;
   uint32_t target_word;
   uint32_t word_count;
};

struct vn_xfb_stream_buffer {
   uint32_t stream;
   uint32_t stride_words;
};

struct vn_xfb_stream_layout {
   uint32_t record_words;
   uint32_t field_count;
   uint32_t max_vertices;
   uint32_t invocations;
   uint32_t stream_mask;
   VkPrimitiveTopology input_topology;
   bool rasterizes;
   struct vn_xfb_stream_buffer buffers[VN_XFB_STREAM_BUFFER_COUNT];
   struct vn_xfb_stream_field fields[VN_XFB_STREAM_FIELD_COUNT];
};

struct vn_xfb_raster_limits {
   uint32_t output_components;
   uint32_t total_output_components;
};

bool vn_xfb_shader_has_multistream(const VkShaderModuleCreateInfo *info);

/* std430 storage control block for xfb-scatter.comp. Bounds and base offsets
 * belong to the current draw, while the rest come from the shader layout.
 */
struct vn_xfb_scatter_slot {
   uint32_t stream;
   uint32_t stride;
   uint32_t base_word;
   uint32_t byte_range;
};

/* Two 64-bit counters represented as pairs to avoid requiring shaderInt64. */
struct vn_xfb_query_value {
   uint32_t written[2];
   uint32_t needed[2];
};

struct vn_xfb_scatter_control {
   uint32_t start_bytes[VN_XFB_STREAM_BUFFER_COUNT];
   uint32_t next_bytes[VN_XFB_STREAM_BUFFER_COUNT];
   struct vn_xfb_query_value queries[VN_XFB_STREAM_BUFFER_COUNT];
   uint32_t record_words;
   uint32_t record_capacity;
   uint32_t group_count;
   uint32_t field_count;
   uint32_t query_mask;
   /* A packed single-stream capture may have fewer records than were
    * generated. Supply the native query pair in needed and put the stream
    * index plus one here. Zero keeps the tagged multi-stream behavior.
    */
   uint32_t native_query_stream;
   uint32_t reserved[2];
   struct vn_xfb_scatter_slot slots[VN_XFB_STREAM_BUFFER_COUNT];
   uint32_t needed[4];
   uint32_t written[4];
   struct vn_xfb_stream_field fields[VN_XFB_STREAM_FIELD_COUNT];
};

/* The caller binds one private XFB buffer. With raster_limits supplied, the
 * rewritten geometry shader rasterizes only stream zero. The device must
 * clip points against all clip planes, with unmodified clip coordinates.
 * On success the caller owns tagged->pCode and uses layout to scatter it.
 * VK_NOT_READY leaves both outputs untouched and indicates an unsupported
 * shader or an insufficient host limit.
 */
VkResult vn_xfb_lower_point_streams(const VkShaderModuleCreateInfo *original,
                                    const char *entry, uint32_t location_limit,
                                    uint32_t stride_limit,
                                    const struct vn_xfb_raster_limits *raster_limits,
                                    VkShaderModuleCreateInfo *tagged,
                                    struct vn_xfb_stream_layout *layout);

/* Pack only stream's fields into native slot zero and omit other emissions.
 * The caller enables rasterization solely for the application's raster stream.
 */
VkResult vn_xfb_lower_point_stream(const VkShaderModuleCreateInfo *original,
                                   const char *entry, uint32_t location_limit,
                                   uint32_t stride_limit, uint32_t stream,
                                   VkShaderModuleCreateInfo *packed,
                                   struct vn_xfb_stream_layout *layout);

#endif
