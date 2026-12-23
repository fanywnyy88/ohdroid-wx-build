// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

const vec2 positions[3] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
layout(location = 0) flat out int draw_tag;

void main()
{
    gl_Position = vec4(positions[gl_VertexIndex % 3], 0, 1);
    draw_tag = gl_VertexIndex / 48;
}
