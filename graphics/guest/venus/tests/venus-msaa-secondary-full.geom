// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

layout(triangles) in;
layout(triangle_strip, max_vertices = 6) out;

void main()
{
    for (int primitive = 0; primitive < 2; primitive++) {
        for (int vertex = 0; vertex < 3; vertex++) {
            gl_Position = gl_in[vertex].gl_Position;
            EmitVertex();
        }
        EndPrimitive();
    }
}
