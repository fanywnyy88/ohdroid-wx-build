// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#ifdef TRIANGLE_INPUT
layout(triangles) in;
layout(points, max_vertices = 9) out;
#else
layout(points) in;
layout(points, max_vertices = 3) out;
#endif
layout(location = 0) flat in uvec4 data[];
#ifdef RASTER_OUTPUT
out gl_PerVertex {
    vec4 gl_Position;
};
#endif

layout(location = 0, stream = 0, xfb_buffer = 0, xfb_stride = 24, xfb_offset = 4) flat out uvec4 payload0;
layout(location = 1, stream = 1, xfb_buffer = 1, xfb_stride = 24, xfb_offset = 4) flat out uvec4 payload1;
layout(location = 2, stream = 0, xfb_buffer = 2, xfb_stride = 16, xfb_offset = 0) flat out uint key0;
layout(location = 3, stream = 1, xfb_buffer = 3, xfb_stride = 16, xfb_offset = 0) flat out uint key1;
#ifdef RASTER_OUTPUT
layout(location = 2, component = 2, stream = 0, xfb_buffer = 2, xfb_stride = 16, xfb_offset = 8) flat out uint serial0;
layout(location = 3, component = 2, stream = 1, xfb_buffer = 3, xfb_stride = 16, xfb_offset = 8) flat out uint serial1;
#else
layout(location = 4, stream = 0, xfb_buffer = 2, xfb_stride = 16, xfb_offset = 8) flat out uint serial0;
layout(location = 5, stream = 1, xfb_buffer = 3, xfb_stride = 16, xfb_offset = 8) flat out uint serial1;
#endif

void capture(uvec4 input_data, uint stream, uint emission)
{
    uvec4 value = input_data + uvec4(emission * 10000, stream * 31, emission, 0);
    uvec2 key = uvec2(input_data.x, (stream << 16) | emission);
#ifdef RASTER_OUTPUT
    // Distinct positions expose accidental rasterization of stream 1.
    gl_Position = vec4(stream == 0 ? 0.25 : 0.75, -0.5, 0.125, 1.0);
#endif
    if (stream == 0) {
        payload0 = value;
        key0 = key.x;
        serial0 = key.y;
        EmitStreamVertex(0);
        EndStreamPrimitive(0);
    } else {
        payload1 = value;
        key1 = key.x;
        serial1 = key.y;
        EmitStreamVertex(1);
        EndStreamPrimitive(1);
    }
}

void main()
{
    for (int i = 0; i < data.length(); ++i) {
        capture(data[i], 0, 0);
        if ((data[i].x & 1) != 0)
            capture(data[i], 1, 1);
        if (data[i].x % 3 == 0)
            capture(data[i], 0, 2);
    }
}
