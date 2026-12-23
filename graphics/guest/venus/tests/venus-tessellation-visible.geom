/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

layout(lines) in;
layout(line_strip, max_vertices = 2) out;
layout(location = 1) in vec4 patch_color[];
layout(location = 1) out vec4 color;

void main()
{
    for (int i = 0; i < 2; ++i) {
        gl_Position = gl_in[i].gl_Position;
        if (patch_color[i].r > 0.3)
            gl_Position.y += 3.0;
        color = patch_color[i];
        EmitVertex();
    }
    EndPrimitive();
}
