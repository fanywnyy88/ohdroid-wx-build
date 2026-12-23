/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

#if defined(TESS_VERTEX)
void main()
{
    gl_Position = vec4(0, 0, 0, 1);
}
#elif defined(TESS_CONTROL)
layout(vertices = 1) out;

void main()
{
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    gl_TessLevelOuter[0] = 2;
    gl_TessLevelOuter[1] = 4;
}
#elif defined(TESS_EVALUATION)
layout(isolines, equal_spacing) in;

void main()
{
    gl_Position = vec4(vec2(-0.75, -0.625) + 1.5 * gl_TessCoord.xy, 0, 1);
}
#else
layout(location = 0) out vec4 color;

void main()
{
    color = vec4(1);
}
#endif
