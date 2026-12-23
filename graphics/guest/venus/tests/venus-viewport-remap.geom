// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#extension GL_GOOGLE_include_directive : require
#include "venus-viewport-scene.glsl"

layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 0) flat in uint vertex_index[];
layout(location = 0) flat out uint index;
#ifndef NATIVE_VIEWPORTS
#ifdef GEOMETRY_CLIP_INPUT
in gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[6];
} gl_in[];
#endif
out gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[6];
};
#endif

void main()
{
#ifdef GEOMETRY_PRIMITIVE_ID
    const uint view_index = uint(gl_PrimitiveIDIn) & 1u;
#else
    const uint view_index = vertex_index[0] & 1u;
#endif
    for (int vertex = 0; vertex < 3; ++vertex) {
#ifdef GEOMETRY_PRIMITIVE_ID
        index = view_index + uint(scene.target.z);
#else
        index = vertex_index[0];
#endif
        // Generate the geometry here to isolate viewport selection at the output stage.
        vec4 position = source_position(vertex, view_index);
#ifdef NATIVE_VIEWPORTS
        gl_ViewportIndex = int(view_index);
#else
        float clip_planes[6];
        position = map_position(position, view_index, clip_planes);
#ifdef GEOMETRY_STATIC_CLIP
        gl_ClipDistance[0] = clip_planes[0];
        gl_ClipDistance[1] = clip_planes[1];
        gl_ClipDistance[2] = clip_planes[2];
        gl_ClipDistance[3] = clip_planes[3];
        gl_ClipDistance[4] = clip_planes[4];
        gl_ClipDistance[5] = clip_planes[5];
#else
        for (int plane = 0; plane < 6; ++plane)
#ifdef GEOMETRY_NO_CLIP
            gl_ClipDistance[plane] = 1.0;
#elif defined(GEOMETRY_CLIP_INPUT)
            gl_ClipDistance[plane] = clip_planes[plane] * gl_in[0].gl_ClipDistance[plane];
#else
            gl_ClipDistance[plane] = clip_planes[plane];
#endif
#endif
#endif
        gl_Position = position;
        EmitVertex();
    }
    EndPrimitive();
}
