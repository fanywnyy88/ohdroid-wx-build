// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

layout(triangles, invocations = 3) in;
layout(location = 0) flat in int input_draw_tag[];
#if defined(COUNT_GS_OUTPUT) || defined(TEST_GS_OUTPUT) || defined(TEST_CLIPPING_INPUT)
layout(triangle_strip, max_vertices = 6) out;
#else
layout(triangle_strip, max_vertices = 3) out;
#endif
#ifdef COUNT_GS_OUTPUT
layout(location = 0, xfb_buffer = 0, xfb_offset = 0) flat out int invocation;
#else
layout(location = 0) flat out int invocation;
#endif
layout(location = 1) flat out int draw_tag;

void main()
{
    for (int vertex = 0; vertex < 3; ++vertex) {
        gl_Position = gl_in[vertex].gl_Position;
        gl_Position.z = 0.125 + float(gl_InvocationID) * 0.125;
        invocation = gl_InvocationID;
        draw_tag = input_draw_tag[vertex];
        EmitVertex();
    }
    EndPrimitive();
#if defined(COUNT_GS_OUTPUT) || defined(TEST_GS_OUTPUT) || defined(TEST_CLIPPING_INPUT)
    if (gl_InvocationID == 0) {
        for (int vertex = 0; vertex < 3; ++vertex) {
#ifdef TEST_CLIPPING_INPUT
            // Alternate fully clipped triangles and subpixel slivers crossing +X.
            float first_x = (gl_PrimitiveIDIn & 1) == 0 ? 0.9375 : 1.0625;
            gl_Position = vec4(vertex == 0 ? first_x : 1.25 + 0.125 * vertex,
                               0.5 * (vertex - 1), 0.25, 1.0);
#else
            // The additional zero-area primitive affects the output count only.
            gl_Position = gl_in[0].gl_Position;
#endif
            invocation = gl_InvocationID;
            draw_tag = input_draw_tag[0];
            EmitVertex();
        }
        EndPrimitive();
    }
#endif
}
