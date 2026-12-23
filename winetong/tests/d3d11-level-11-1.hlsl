// SPDX-License-Identifier: GPL-2.0-or-later
struct VertexOutput {
    float4 position : SV_Position;
    nointerpolation uint primitive_index : PRIMITIVE_INDEX;
};

VertexOutput draw_vertex(uint vertex : SV_VertexID)
{
    VertexOutput output;
    output.primitive_index = vertex / 3;
    vertex %= 3;
    output.position = float4(vertex == 1 ? 3 : -1, vertex == 2 ? -3 : 1, 0, 1);
    return output;
}

uint4 draw_uint(VertexOutput input) : SV_Target
{
    return input.primitive_index == 0 ? uint4(0x36, 0x81, 0xca, 0x12)
                               : uint4(0xe5, 0xac, 0x43, 0xb7);
}

float4 draw_unorm(VertexOutput input) : SV_Target
{
    return float4(draw_uint(input)) / 255.0;
}

RWByteAddressBuffer vertex_results : register(u1);

VertexOutput atomic_vertex(uint vertex : SV_VertexID)
{
    uint ticket;
    vertex_results.InterlockedAdd(0, 1, ticket);
    vertex_results.Store(4 + 4 * vertex, ticket + 1);
    return draw_vertex(vertex);
}

float4 present_vertex(uint vertex : SV_VertexID) : SV_Position
{
    uint ticket;
    vertex_results.InterlockedAdd(0, 1, ticket);
    float x = vertex == 0 ? -0.5 : (vertex == 1 ? 0 : 0.5);
    return float4(x, vertex == 1 ? 0.54 : -0.5, float(ticket & 31) / 32, 1);
}

float4 present_input(float2 position : POSITION) : SV_Position
{
    uint ticket = 0;
    if (abs(position.y) > 0.3)
        vertex_results.InterlockedAdd(0, 1, ticket);
    return float4(position, float(ticket & 31) / 32, 1);
}
