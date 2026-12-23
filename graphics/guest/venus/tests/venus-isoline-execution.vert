/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

layout(location = 0) in vec4 position;
layout(location = 1) in vec4 color;
layout(location = 1) out vec4 raster_color;

void main()
{
    gl_Position = position;
    raster_color = color;
#ifdef INSTANCED_REPLAY
    gl_Position.y = (float(gl_InstanceIndex) + 0.5) * (2.0 / 32.0) - 1.0;
    raster_color.r = (float(gl_InstanceIndex) + 1.0) / 32.0;
#endif
}
