// SPDX-License-Identifier: GPL-2.0-or-later
struct VertexOutput
{
    float4 position : SV_Position;
    nointerpolation int draw_tag : TEXCOORD0;
};

VertexOutput main(uint vertex : SV_VertexID)
{
    const float2 positions[3] = { float2(-1, -1), float2(3, -1), float2(-1, 3) };
    VertexOutput output;
    output.position = float4(positions[vertex % 3], 0, 1);
    output.draw_tag = vertex / 48;
    return output;
}
