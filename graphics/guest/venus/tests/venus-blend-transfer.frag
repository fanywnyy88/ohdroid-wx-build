// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

layout(set = 0, binding = 0) uniform sampler2D images[4];

#if defined(SEED_CHANNELS)
layout(location = 0) out vec4 planes[4];
#else
layout(location = 0) out vec4 color;
#endif

void main()
{
    const ivec2 pixel = ivec2(gl_FragCoord.xy);
#if defined(SEED_CHANNELS)
    const vec4 original = texelFetch(images[0], pixel, 0);
    for (int c = 0; c < 4; c++)
        planes[c] = vec4(original[c], 0.0, 0.0, 0.0);
#elif defined(MERGE_CHANNELS)
    color = vec4(texelFetch(images[0], pixel, 0).r, texelFetch(images[1], pixel, 0).r,
                 texelFetch(images[2], pixel, 0).r, texelFetch(images[3], pixel, 0).r);
#elif defined(FOLLOW_BLEND)
    color = vec4(0.125, 0.25, 0.0, 0.25);
#else
    color = texelFetch(images[0], pixel, 0);
#endif
}
