// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
layout(location = 0) in uvec4 input_data;
#ifdef NATIVE_XFB
layout(location = 0, xfb_buffer = 0, xfb_stride = 16, xfb_offset = 0) flat out uvec4 data;
#else
layout(location = 0) flat out uvec4 data;
#endif
void main()
{
    data = input_data;
    gl_Position = vec4(0, 0, 0, 1);
}
