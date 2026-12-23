// SPDX-License-Identifier: GPL-2.0-or-later

struct Vertex
{
    float4 position : SV_Position;
    float4 color : COLOR0;
};

[maxvertexcount(3)]
void geometry_main(triangle Vertex input[3], inout TriangleStream<Vertex> output)
{
    output.Append(input[0]);
    output.Append(input[1]);
    output.Append(input[2]);
    output.RestartStrip();
}

RWBuffer<uint> values : register(u0);

[numthreads(2, 1, 1)]
void compute_main(uint3 invocation : SV_DispatchThreadID)
{
    values[invocation.x] = invocation.x + 1;
}
