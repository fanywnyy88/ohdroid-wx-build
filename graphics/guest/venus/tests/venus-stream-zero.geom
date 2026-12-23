// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

layout(points) in;
layout(points, max_vertices = 1) out;
layout(location = 0) in vec4 source_value[];
layout(location = 0, stream = 0, xfb_buffer = 0, xfb_offset = 0, xfb_stride = 16) out vec4 captured;

void main()
{
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    captured = source_value[0];
    EmitStreamVertex(0);
    EndStreamPrimitive(0);
}
