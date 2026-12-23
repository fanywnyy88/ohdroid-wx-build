// SPDX-License-Identifier: GPL-2.0-or-later
#version 450

layout(location = 0) out vec4 color;

#ifdef COUNT_FRAGMENTS
#ifdef COUNT_DRAW_INDEX
layout(location = 0) flat in uint draw_index;
#ifdef COUNT_INSTANCE_BATCHES
layout(location = 1) flat in uint last_instance;
#endif
#endif
#ifdef COUNT_GEOMETRY
layout(location = 0) flat in int invocation;
layout(location = 1) flat in int draw_tag;
#endif
layout(set = 0, binding = 0, std430) buffer Counts {
    uint counts[4];
#ifdef COUNT_DRAW_INDEX
    uint index_counts[4][4];
#ifdef COUNT_INSTANCE_BATCHES
    uint last_counts[4];
#endif
#endif
#ifdef COUNT_GEOMETRY
    uint geometry[4][3];
    uint halves[4][2];
    uint draw_tags[4][3];
#endif
} app;
layout(push_constant) uniform Draw {
    uint slot;
} draw;
#endif

void main()
{
#ifdef COUNT_FRAGMENTS
    atomicAdd(app.counts[draw.slot], 1);
#ifdef COUNT_DRAW_INDEX
    const uint tag = draw_index == 0 ? 0 : draw_index == 64 ? 1 : draw_index == 128 ? 2 : 3;
    atomicAdd(app.index_counts[draw.slot][tag], 1);
#ifdef COUNT_INSTANCE_BATCHES
    atomicAdd(app.last_counts[draw.slot], last_instance);
#endif
#endif
#ifdef COUNT_GEOMETRY
    if (invocation >= 0 && invocation < 3)
        atomicAdd(app.geometry[draw.slot][invocation], 1);
    atomicAdd(app.halves[draw.slot][int(gl_FragCoord.x) >= 2 ? 1 : 0], 1);
    if (draw_tag >= 1 && draw_tag <= 3)
        atomicAdd(app.draw_tags[draw.slot][draw_tag - 1], 1);
#endif
    if ((int(gl_FragCoord.x) & 1) != 0)
        discard;
#endif
#ifdef COUNT_INSTANCE_BATCHES
    color = last_instance != 0 ? vec4(0, 1, 1, 1) : vec4(1, 0, 1, 1);
#else
    color = vec4(1, 0, 1, 1);
#endif
}
