// SPDX-License-Identifier: GPL-2.0-or-later
#version 460

layout(location = 0) flat out uint primitive_index;

void main()
{
    const vec2 positions[] = vec2[](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    gl_Position = vec4(positions[gl_VertexIndex % 3], 0, 1);
    primitive_index = uint(gl_VertexIndex / 3);
}
