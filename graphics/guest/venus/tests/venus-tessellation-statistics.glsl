/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

#if defined(TESS_VERTEX)
void main()
{
    gl_Position = vec4(float(gl_VertexIndex), 0, 0, 1);
}
#elif defined(TESS_CONTROL)
layout(vertices = 1) out;

void main()
{
    gl_out[gl_InvocationID].gl_Position = gl_in[0].gl_Position;
    const bool discard_patch = gl_in[0].gl_Position.x == 2;
#if defined(DOMAIN_LINES)
    gl_TessLevelOuter[0] = discard_patch ? 0 : 2;
    gl_TessLevelOuter[1] = 4.25;
#else
    gl_TessLevelOuter[0] = discard_patch ? 0 : 4;
    gl_TessLevelOuter[1] = 4;
    gl_TessLevelOuter[2] = 4;
    gl_TessLevelOuter[3] = 4;
    gl_TessLevelInner[0] = 3.5;
    gl_TessLevelInner[1] = 3.5;
#endif
}
#elif defined(TESS_EVALUATION)
#if defined(DOMAIN_LINES)
layout(isolines, fractional_odd_spacing) in;
#elif defined(DOMAIN_QUADS)
layout(quads, fractional_even_spacing, ccw) in;
#else
layout(triangles, equal_spacing, ccw) in;
#endif
#if defined(TESS_POINTS)
layout(point_mode) in;
#endif
#if defined(TESS_CAPTURE)
layout(location = 0, xfb_buffer = 0, xfb_offset = 0) out vec4 captured;
#endif

void main()
{
    gl_Position = vec4(gl_TessCoord.xy - 0.5, 0.5, 1);
#if defined(TESS_POINTS)
    gl_PointSize = 1;
#endif
#if defined(TESS_CAPTURE)
    captured = gl_Position;
#endif
}
#elif defined(TESS_GEOMETRY)
#if defined(DOMAIN_LINES)
layout(lines) in;
#else
layout(triangles) in;
#endif
layout(points, max_vertices = 2) out;
layout(location = 0, xfb_buffer = 0, xfb_offset = 0) out vec4 captured;

void main()
{
    for (int vertex = 0; vertex < 2; vertex++) {
        gl_Position = gl_in[vertex].gl_Position;
        gl_PointSize = 1;
        captured = gl_Position;
        EmitVertex();
        EndPrimitive();
    }
}
#endif
