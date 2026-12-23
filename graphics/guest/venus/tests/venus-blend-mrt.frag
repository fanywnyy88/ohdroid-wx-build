// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
layout(location = 0) flat in vec3 primary;
layout(location = 1) flat in vec3 factors;
layout(location = 0) out vec4 red;
layout(location = 1) out vec4 green;
layout(location = 2) out vec4 blue;
void main()
{
    red = vec4(primary.r, 0, 0, factors.r);
    green = vec4(0, primary.g, 0, factors.g);
    blue = vec4(0, 0, primary.b, factors.b);
}
