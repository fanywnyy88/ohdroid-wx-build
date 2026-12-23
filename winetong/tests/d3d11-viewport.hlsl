// SPDX-License-Identifier: GPL-2.0-or-later

float4 triangle_position(uint vertex)
{
    return float4(vertex == 1 ? 3.0 : -1.0, vertex == 2 ? 3.0 : -1.0, 0.5, 1.0);
}

float4 vertex_main(uint vertex : SV_VertexID) : SV_Position
{
    return triangle_position(vertex % 3);
}

struct GeometryInput {
    float4 position : SV_Position;
};

struct GeometryOutput {
    float4 position : SV_Position;
    uint viewport : SV_ViewportArrayIndex;
};

[maxvertexcount(3)]
void geometry_main(triangle GeometryInput vertices[3], uint primitive : SV_PrimitiveID,
                   inout TriangleStream<GeometryOutput> triangles)
{
    for (uint vertex = 0; vertex < 3; ++vertex) {
        GeometryOutput output;
        output.position = triangle_position(vertex);
        output.viewport = primitive & 1;
        triangles.Append(output);
    }
}

float4 pixel_main() : SV_Target
{
    return float4(1, 0, 0, 1);
}
