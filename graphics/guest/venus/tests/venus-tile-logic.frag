// SPDX-License-Identifier: GPL-2.0-or-later
#version 460

#ifdef USE_TILE
#extension GL_EXT_shader_tile_image : require
layout(push_constant) uniform Logic { uint truth_table; } logic;
#ifdef UINT_TARGET
layout(location = 0) tileImageEXT uattachmentEXT target_color;
#else
layout(location = 0) tileImageEXT attachmentEXT target_color;
#endif
#endif

layout(location = 0) flat in uint primitive_index;
#ifdef UINT_TARGET
layout(location = 0) out uvec4 output_color;
#else
layout(location = 0) out vec4 output_color;
#endif

void main()
{
    uvec4 source = primitive_index == 0 ? uvec4(0x36, 0x81, 0xca, 0x12)
                                        : uvec4(0xe5, 0xac, 0x43, 0xb7);
#ifdef USE_TILE
#ifdef UINT_TARGET
    uvec4 dest = colorAttachmentReadEXT(target_color);
#else
    uvec4 dest = uvec4(roundEven(clamp(colorAttachmentReadEXT(target_color), 0.0, 1.0) * 255.0));
#endif
    uvec4 masks[4] = uvec4[](~source & ~dest, ~source & dest, source & ~dest, source & dest);
    uvec4 result = uvec4(0);
    for (uint i = 0; i < 4; ++i)
        if ((logic.truth_table & (1u << i)) != 0)
            result |= masks[i];
    source = result & 0xffu;
#endif
#ifdef UINT_TARGET
    output_color = source;
#else
    output_color = vec4(source) / 255.0;
#endif
}
