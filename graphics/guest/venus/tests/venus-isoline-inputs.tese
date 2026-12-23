/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

layout(isolines, equal_spacing) in;
layout(location = 2) in vec4 positions[][1];
layout(location = 0) patch in vec4 patch_data[2];
layout(location = 1) out vec4 color;

void main()
{
#ifdef READ_CONTROL_POINTS
    vec2 lower = mix(positions[0][0].xy, positions[1][0].xy, gl_TessCoord.x);
    vec2 upper = mix(positions[2][0].xy, positions[3][0].xy, gl_TessCoord.x);
    vec2 position = mix(lower, upper, gl_TessCoord.y);
#else
    vec2 position = vec2(-0.875, -0.75) + vec2(0.75, 1.5) * gl_TessCoord.xy;
#endif
    gl_Position = vec4(position, 0.5, 1);
    color = vec4(patch_data[0].y, 173, 29, 255) / 255;
}
