/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

#ifdef LOAD_NONE_VERTEX
void main()
{
    const vec2 positions[3] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    gl_Position = vec4(positions[gl_VertexIndex], 0, 1);
}
#else
layout(location = 0) out vec4 active_color;

void main()
{
    active_color = vec4(1, 0, 1, 1);
}
#endif
