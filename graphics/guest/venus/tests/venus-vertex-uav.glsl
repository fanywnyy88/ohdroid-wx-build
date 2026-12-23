// SPDX-License-Identifier: GPL-2.0-or-later

layout(push_constant) uniform Draw {
    uint vertex_count;
    uint instance_count;
    uint first_vertex;
    uint first_instance;
} draw;

struct VertexResult {
    vec4 position;
    uint ticket;
};

#ifndef REPLAY_VERTEX
layout(set = 0, binding = 0, std430) buffer Uav {
    uint counter;
    uint tickets[];
} uav;

VertexResult run_vertex(uint vertex, uint instance)
{
    uint relative_vertex = vertex - draw.first_vertex;
    uint relative_instance = instance - draw.first_instance;
    uint ticket = atomicAdd(uav.counter, 1) + 1;
    uav.tickets[instance * 16 + vertex] = ticket;

    uint corner = relative_vertex % 3;
    float x = float(relative_instance) - 1 + (corner == 1 ? 1 : 0);
    float y = corner == 2 ? 1 : -1;
    // The second triangle of each instance is outside the clip volume.
    if (relative_vertex >= 3)
        x += 4;
    return VertexResult(vec4(x, y, float(ticket) / 32, 1), ticket);
}
#endif
