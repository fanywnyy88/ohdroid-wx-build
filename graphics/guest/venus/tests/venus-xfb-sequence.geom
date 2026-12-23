// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
layout(points) in;
layout(points, max_vertices = 2) out;

#ifdef RASTER_OUTPUT
out gl_PerVertex {
    vec4 gl_Position;
};
#endif
layout(location = 0) flat in uvec4 data[];
#ifdef NATIVE_XFB
layout(location = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) flat out uvec4 output0;
#else
layout(location = 0, stream = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) flat out uvec4 output0;
layout(location = 1, stream = 1, xfb_buffer = 1, xfb_stride = 16, xfb_offset = 0) flat out uvec4 output1;
#endif

void main()
{
    output0 = data[0];
#ifdef NATIVE_XFB
    EmitVertex();
    EndPrimitive();
#else
#ifdef RASTER_OUTPUT
    gl_Position = vec4(0.25, -0.5, 0.125, 1.0);
#endif
    EmitStreamVertex(0);
    EndStreamPrimitive(0);
    output1 = data[0] + uvec4(13, 19, 23, 31);
#ifdef RASTER_OUTPUT
    gl_Position = vec4(0.75, -0.5, 0.125, 1.0);
#endif
    EmitStreamVertex(1);
    EndStreamPrimitive(1);
#endif
}
