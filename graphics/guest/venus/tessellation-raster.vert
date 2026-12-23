/* SPDX-License-Identifier: MIT */
#version 450
#extension GL_GOOGLE_include_directive : require
#define VN_TESS_GLSL
#include "vn_tess_batch_layout.h"

layout(location = VN_TESS_RASTER_POSITION) in vec4 position;
layout(location = VN_TESS_RASTER_COLOR) in vec4 color;
layout(location = VN_TESS_RASTER_LOCATION_0) in vec4 location_0;
#ifdef VN_TESS_XFB
// The driver replaces these offsets and removes uncaptured fields.
layout(location = 0, xfb_buffer = 0, xfb_stride = 48, xfb_offset = 32) out vec4 raster_location_0;
layout(location = 1, xfb_buffer = 0, xfb_stride = 48, xfb_offset = 16) out vec4 raster_color;
layout(location = 2, xfb_buffer = 0, xfb_stride = 48, xfb_offset = 0) out vec4 capture_position;
#else
layout(location = 0) out vec4 raster_location_0;
layout(location = 1) out vec4 raster_color;
#endif
#ifdef VN_TESS_GEOMETRY_ID
layout(location = VN_TESS_GEOMETRY_PATCH_LOCATION) flat out uint patch_id;
#endif
#if defined(VN_TESS_GEOMETRY_ID) || defined(VN_TESS_GEOMETRY_POSITION)
layout(location = VN_TESS_GEOMETRY_POSITION_LOCATION) out vec4 geometry_position;
#endif

void main()
{
    gl_Position = position;
    gl_PointSize = 1.0;
    raster_location_0 = location_0;
    raster_color = color;
#ifdef VN_TESS_XFB
    capture_position = position;
#endif
#ifdef VN_TESS_GEOMETRY_ID
    patch_id = uint(gl_InstanceIndex);
#endif
#if defined(VN_TESS_GEOMETRY_ID) || defined(VN_TESS_GEOMETRY_POSITION)
    geometry_position = position;
#endif
}
