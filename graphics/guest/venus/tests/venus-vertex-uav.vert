// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#include "venus-vertex-uav.glsl"

layout(location = 0) flat out uint out_ticket;

#ifdef REPLAY_VERTEX
layout(set = 0, binding = 1, std430) readonly buffer Outputs {
    VertexResult vertices[];
} output_data;
#endif

void main()
{
    uint vertex = uint(gl_VertexIndex);
    uint instance = uint(gl_InstanceIndex);
#ifdef REPLAY_VERTEX
    uint slot = (instance - draw.first_instance) * draw.vertex_count + vertex - draw.first_vertex;
    VertexResult value = output_data.vertices[slot];
#else
    VertexResult value = run_vertex(vertex, instance);
#endif
    gl_Position = value.position;
    out_ticket = value.ticket;
}
