// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

layout(location = 0) in vec4 vertex;
layout(location = 0, xfb_buffer = 0, xfb_offset = 0, xfb_stride = 16) out vec4 captured;

void main()
{
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    gl_PointSize = 1.0;
    captured = vertex;
}
