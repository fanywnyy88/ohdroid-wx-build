// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
layout(location = 0) flat in vec3 primary;
layout(location = 1) flat in vec3 factors;
layout(location = 0, index = 0) out vec4 source;
layout(location = 0, index = 1) out vec4 secondary;
void main()
{
    source = vec4(primary, 1);
    secondary = vec4(factors, 1);
}
