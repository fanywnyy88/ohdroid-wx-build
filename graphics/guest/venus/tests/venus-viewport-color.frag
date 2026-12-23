// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
layout(location = 0) flat in uint index;
layout(location = 0) out vec4 color;

void main()
{
    const uint bits = index + 1u;
    color = vec4(float(bits & 1u), float((bits >> 1) & 1u), float((bits >> 2) & 1u), 1.0);
}
