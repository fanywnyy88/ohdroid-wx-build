// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

layout(location = 0) flat in vec3 primary;
layout(location = 1) flat in vec3 factors;

#ifdef SPLIT_CHANNELS
layout(location = 0) out vec4 planes[4];
#else
layout(location = 0, index = 0) out vec4 source;
layout(location = 0, index = 1) out vec4 secondary;
#endif

void main()
{
    const bool second = primary.r == 0.25;
    const vec4 first_source = vec4(primary, second ? 0.5 : 0.375);
    const vec4 second_source = vec4(factors, second ? 0.25 : 0.5);
#ifdef SPLIT_CHANNELS
    const vec4 weighted = first_source * vec4(vec3(second_source.a), 1.0 - second_source.a);
    const vec4 dst_factor = vec4(1.0 - second_source.rgb, second_source.a);
    for (int c = 0; c < 4; c++)
        planes[c] = vec4(weighted[c], 0.0, 0.0, dst_factor[c]);
#else
    source = first_source;
    secondary = second_source;
#endif
}
