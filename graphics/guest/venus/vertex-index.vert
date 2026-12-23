// SPDX-License-Identifier: MIT
#version 450

layout(location = 0, xfb_buffer = 0, xfb_offset = 0, xfb_stride = 4) flat out uint absolute_index;

void main()
{
    absolute_index = uint(gl_VertexIndex);
    gl_Position = vec4(0, 0, 0, 1);
    gl_PointSize = 1;
}
