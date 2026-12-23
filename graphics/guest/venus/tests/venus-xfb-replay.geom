// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
layout(points) in;
layout(points, max_vertices = 3) out;
layout(location = 0) flat in uvec4 data[];
out gl_PerVertex {
    vec4 gl_Position;
};

#ifdef PACKED_XFB
layout(location = 0, xfb_buffer = 0, xfb_stride = 32, xfb_offset = 0) flat out uint tag;
layout(location = 1, xfb_buffer = 0, xfb_stride = 32, xfb_offset = 4) flat out uvec4 payload;
layout(location = 2, xfb_buffer = 0, xfb_stride = 32, xfb_offset = 20) flat out uint key;
layout(location = 3, xfb_buffer = 0, xfb_stride = 32, xfb_offset = 24) flat out uint serial;
#elif SELECT_XFB_STREAM == 0
layout(location = 0, xfb_buffer = 0, xfb_stride = 24, xfb_offset = 4) flat out uvec4 payload;
layout(location = 2, xfb_buffer = 2, xfb_stride = 16, xfb_offset = 0) flat out uint key;
layout(location = 2, component = 2, xfb_buffer = 2, xfb_stride = 16, xfb_offset = 8) flat out uint serial;
#elif SELECT_XFB_STREAM == 1
layout(location = 1, xfb_buffer = 1, xfb_stride = 24, xfb_offset = 4) flat out uvec4 payload;
layout(location = 3, xfb_buffer = 3, xfb_stride = 16, xfb_offset = 0) flat out uint key;
layout(location = 3, component = 2, xfb_buffer = 3, xfb_stride = 16, xfb_offset = 8) flat out uint serial;
#else
#error SELECT_XFB_STREAM must be 0 or 1
#endif

void capture(uint emission)
{
    uint stream = SELECT_XFB_STREAM;
#ifdef PACKED_XFB
    tag = stream;
#endif
    payload = data[0] + uvec4(emission * 10000, stream * 31, emission, 0);
    key = data[0].x;
    serial = (stream << 16) | emission;
    gl_Position = vec4(stream == 0 ? 0.25 : 0.75, -0.5, 0.125, 1.0);
    EmitVertex();
    EndPrimitive();
}

void main()
{
#if SELECT_XFB_STREAM == 0
    capture(0);
    if (data[0].x % 3 == 0)
        capture(2);
#else
    if ((data[0].x & 1) != 0)
        capture(1);
#endif
}
