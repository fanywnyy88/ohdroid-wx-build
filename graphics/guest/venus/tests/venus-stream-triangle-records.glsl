// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

#ifdef STREAM_RECORD_VERTEX
layout(location = 0) in vec4 input_position;
layout(location = 1) in vec4 input_color;
layout(location = 1) out vec4 vertex_color;
layout(location = 3) out vec4 vertex_position;

void main()
{
    gl_Position = input_position;
    vertex_position = input_position;
    vertex_color = input_color;
}
#else
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 1) in vec4 vertex_color[];
layout(location = 3) in vec4 vertex_position[];
layout(xfb_buffer = 0, xfb_stride = 32) out;

#ifdef STREAM_RECORD_PACKED
layout(location = 0, stream = 0, xfb_offset = 0) out vec4 record[2];
#else
layout(location = 0, stream = 0, xfb_offset = 0) out vec4 record_position;
layout(location = 1, stream = 0, xfb_offset = 16) out vec4 record_color;
#endif

void emit_record(int vertex)
{
#ifdef STREAM_RECORD_PACKED
    record[0] = vertex_position[vertex];
    record[1] = vertex_color[vertex];
#else
    record_position = vertex_position[vertex];
    record_color = vertex_color[vertex];
#endif
    EmitStreamVertex(0);
}

void main()
{
    emit_record(0);
    emit_record(1);
    emit_record(2);
    EndStreamPrimitive(0);
}
#endif
