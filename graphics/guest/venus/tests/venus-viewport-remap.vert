// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef NATIVE_VIEWPORTS
#extension GL_ARB_shader_viewport_layer_array : require
#endif

#include "venus-viewport-scene.glsl"
layout(location = 0) flat out uint index;
#if !defined(NATIVE_VIEWPORTS) && (!defined(VIEWPORT_GEOMETRY) || defined(GEOMETRY_CLIP_INPUT))
out gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[6];
};
#endif

void main()
{
    const uint view_index = uint(gl_VertexIndex / 3);
    vec4 position = source_position(gl_VertexIndex % 3, view_index);
    index = view_index + uint(scene.target.z);
#if defined(NATIVE_VIEWPORTS)
    gl_ViewportIndex = int(view_index);
#elif !defined(VIEWPORT_GEOMETRY)
    float clip_planes[6];
    position = map_position(position, view_index, clip_planes);
    for (int i = 0; i < 6; ++i)
        gl_ClipDistance[i] = clip_planes[i];
#elif defined(GEOMETRY_CLIP_INPUT)
    for (int i = 0; i < 6; ++i)
        gl_ClipDistance[i] = 1.0;
#endif
    gl_Position = position;
}
