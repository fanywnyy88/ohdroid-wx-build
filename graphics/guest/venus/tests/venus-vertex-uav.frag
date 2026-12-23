// SPDX-License-Identifier: GPL-2.0-or-later
#version 450
#ifdef DXVK_VERTEX
layout(location = 0) in vec4 clip_position;
layout(location = 1) flat in float primitive;
#else
layout(location = 0) flat in uint ticket;
#endif
layout(location = 0) out uvec4 color;

void main()
{
#ifdef DXVK_VERTEX
    color = uvec4(17 + floatBitsToUint(primitive),
                  clip_position.x >= 0 ? 43 : 42,
                  clip_position.y >= 0 ? 18 : 17, 255);
#else
    color = uvec4(ticket, 42, 17, 255);
#endif
}
