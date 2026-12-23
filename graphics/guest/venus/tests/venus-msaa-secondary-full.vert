// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

#ifdef VN_MSAA_VERTEX_INPUT
layout(location = 0) in vec3 position;
#else
const vec2 positions[] = vec2[](
    vec2(-1, -1), vec2(1, -1), vec2(-1, 1),
    vec2(0.25, 1), vec2(1, 0.25), vec2(1, 1));
#endif

void main()
{
#ifdef VN_MSAA_VERTEX_INPUT
    gl_Position = vec4(position, 1);
#else
    gl_Position = vec4(positions[gl_VertexIndex], 0, 1);
#endif
}
