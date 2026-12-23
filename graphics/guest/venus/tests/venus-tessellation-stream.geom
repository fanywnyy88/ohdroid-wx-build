/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

layout(lines, invocations = 2) in;
layout(points, max_vertices = 1) out;
layout(location = 1) in vec4 patch_color[];
layout(location = 0, xfb_buffer = 0, xfb_stride = 24, xfb_offset = 4) flat out uvec4 record;

void main()
{
    gl_Position = gl_in[0].gl_Position;
    record = uvec4(uint(gl_PrimitiveIDIn), uint(gl_InvocationID),
                   floatBitsToUint(patch_color[0].r), floatBitsToUint(patch_color[1].g));
    EmitVertex();
    EndPrimitive();
}
