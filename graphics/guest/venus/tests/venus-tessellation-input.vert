/* SPDX-License-Identifier: GPL-2.0-or-later */
#version 450

layout(location = 0) in vec3 position;
layout(location = 0) out vec3 control_point;
layout(set = 2, binding = 5, std140) uniform Configuration {
    vec4 scale;
} config;

void main()
{
    control_point = vec3(position.y * config.scale.x + float(gl_VertexIndex),
                         position.x + float(gl_InstanceIndex) * config.scale.y,
                         position.z);
}
