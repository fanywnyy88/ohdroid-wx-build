// SPDX-License-Identifier: GPL-2.0-or-later
#version 460
#pragma use_vulkan_memory_model

#if defined(PATCH_PROBE_NATIVE_INPUT)

layout(location = 0) in vec2 position;
layout(location = 1) in vec2 normalized;
layout(location = 2) in int signed_offset;
layout(location = 3) in uint unsigned_offset;
layout(location = 0) out vec3 point;

void main()
{
    vec2 offset = vec2(normalized.x - normalized.y + float(gl_VertexIndex) / 32.0,
                      (float(signed_offset) + float(unsigned_offset) + float(gl_InstanceIndex)) / 64.0);
    point = vec3(position + offset * 0.125, 0.0);
}

#elif defined(PATCH_PROBE_VERTEX)

layout(location = 0) in vec3 position;
layout(location = 0) out vec3 point;

void main()
{
    point = position;
}

#elif defined(PATCH_PROBE_CONTROL)

layout(vertices = 5) out;
layout(location = 0) in vec3 vertices[];
layout(location = 2) out vec4 corners[][1];
layout(location = 0) patch out vec4 data[1];

void main()
{
    vec3 position = gl_InvocationID < gl_PatchVerticesIn ? vertices[gl_InvocationID] :
        vertices[1] + vertices[2] - vertices[0];
    corners[gl_InvocationID][0] = vec4(position.xy * 0.5, 0.5, 1.0);
    if (gl_InvocationID == 0) {
        gl_TessLevelOuter[0] = gl_PatchVerticesIn == 3 ? 4.0 : 0.0;
        gl_TessLevelOuter[1] = 4.0;
        data[0] = vec4(float(gl_PrimitiveID), 0.0, 0.0, 0.0);
    }
}

#elif defined(PATCH_PROBE_EVALUATION)

layout(isolines, equal_spacing) in;
layout(location = 2) in vec4 corners[][1];
layout(location = 0) patch in vec4 data[1];
layout(set = 0, binding = 640) uniform PositionOffset { vec4 shift; } configuration;
layout(location = 0) out vec4 interpolator;
layout(location = 1) out vec4 color;
// The probe builder turns this into a standalone Position built-in.
layout(location = 2) out vec4 position;

void main()
{
    vec4 bottom = mix(corners[0][0], corners[1][0], gl_TessCoord.x);
    vec4 top = mix(corners[2][0], corners[gl_PatchVerticesIn - 1][0], gl_TessCoord.x);
    position = mix(bottom, top, gl_TessCoord.y) + configuration.shift * vec4(1, 0, 0, 0);
    interpolator = position;
    color = vec4(1.0 - data[0].x, data[0].x, 0.0, 1.0);
}

#elif defined(PATCH_PROBE_FRAGMENT)

layout(location = 1) in vec4 color;
layout(location = 0) out vec4 pixel;

void main()
{
    pixel = color;
}

#endif
