// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

#ifdef VN_MSAA_DEPTH_RESOLVE
void main()
{
    gl_FragDepth = 0.25;
}
#else
layout(location = 0) out vec4 color;

void main()
{
    color = vec4(1, 0, 1, 1);
}
#endif
