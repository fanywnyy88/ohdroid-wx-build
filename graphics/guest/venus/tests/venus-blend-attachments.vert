// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#ifndef POSITION_ONLY
layout(location = 0) flat out vec3 primary;
layout(location = 1) flat out vec3 factors;
#endif
void main()
{
    const vec2 vertices[3] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
    gl_Position = vec4(vertices[gl_VertexIndex % 3], 0, 1);
#ifndef POSITION_ONLY
    const bool second = gl_VertexIndex >= 3;
    primary = second ? vec3(0.25, 0.125, 0.125) : vec3(0.125, 0.25, 0.0625);
    factors = second ? vec3(0.75, 0.50, 0.25) : vec3(0.5, 0.25, 0.75);
#endif
}
