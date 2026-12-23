/* SPDX-License-Identifier: MIT */
#ifndef VN_CLIPPING_STATISTICS_H
#define VN_CLIPPING_STATISTICS_H

#define VN_CLIPPING_GROUP_SIZE 64
#define VN_CLIPPING_MAX_DISTANCES 8
#define VN_CLIPPING_DEPTH (1u << 0)
#define VN_CLIPPING_NEGATIVE_ONE_TO_ONE (1u << 1)
#define VN_CLIPPING_POINT_USER_PLANES_ONLY (1u << 2)
#define VN_CLIPPING_CAPTURE_BYTE_COUNT (1u << 3)
#define VN_CLIPPING_CAPTURE_CURSOR (1u << 4)
#define VN_CLIPPING_CAPTURE_REPLAY (1u << 5)
#define VN_CLIPPING_CAPTURE_HEADER_WORDS 4

#ifndef VN_CLIPPING_SHADER
#include <stdint.h>

/* The 16-byte input header contains 64-bit XFB written/needed query values,
 * or a 32-bit byte count with VN_CLIPPING_CAPTURE_BYTE_COUNT. Vertex records
 * containing Position, ClipDistance and CullDistance follow the header.
 * Cursor captures keep the native overflow query after the vertex records.
 */
struct vn_clipping_statistics_push {
   uint32_t count_word;
   uint32_t availability_word;
   uint32_t primitive_capacity;
   uint32_t vertices_per_primitive;
   uint32_t clip_distances;
   uint32_t cull_distances;
   uint32_t flags;
   uint32_t geometry_count_word;
   uint32_t clipping_input_word;
   uint32_t replay_vertex_count;
   uint32_t replay_vertex_words;
   uint32_t replay_position_word;
};

static inline uint64_t
vn_clipping_capture_bytes(const struct vn_clipping_statistics_push *clip)
{
   const uint64_t words_per_vertex = 4 + clip->clip_distances + clip->cull_distances;
   return words_per_vertex * clip->vertices_per_primitive * clip->primitive_capacity * sizeof(uint32_t);
}

static inline uint64_t
vn_clipping_query_offset(const struct vn_clipping_statistics_push *clip)
{
   /* The two native query results are 64-bit aligned. */
   return 2 * sizeof(uint64_t) + ((vn_clipping_capture_bytes(clip) + 7) & ~UINT64_C(7));
}
#endif

#endif
