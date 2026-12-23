// SPDX-License-Identifier: GPL-2.0-or-later
#if defined(TRIANGLE_DOMAIN)
#define DOMAIN "tri"
#define TOPOLOGY "triangle_cw"
#define OUTER_COUNT 3
#define INNER_COUNT 1
#define DOMAIN_COORDS float3
#elif defined(QUAD_DOMAIN)
#define DOMAIN "quad"
#define TOPOLOGY "triangle_cw"
#define OUTER_COUNT 4
#define INNER_COUNT 2
#define DOMAIN_COORDS float2
#else
#define DOMAIN "isoline"
#define TOPOLOGY "line"
#define OUTER_COUNT 2
#define INNER_COUNT 0
#define DOMAIN_COORDS float2
#endif

#if defined(FRACTIONAL_ODD)
#define PARTITION "fractional_odd"
#elif defined(FRACTIONAL_EVEN)
#define PARTITION "fractional_even"
#else
#define PARTITION "integer"
#endif

struct ControlPoint
{
    float2 position : POSITION;
    float factor : TEXCOORD0;
};

void vertex_main(float3 data : INPUT, out float2 p : POSITION, out float f : TEXCOORD0)
{
    p = data.xy;
    f = data.z;
}

float4 pixel_main(float4 pos : SV_Position, float4 color : COLOR0) : SV_Target
{
    return color * pos.w;
}

struct PatchFactors
{
    float outer[OUTER_COUNT] : SV_TessFactor;
#if INNER_COUNT
    float inner[INNER_COUNT] : SV_InsideTessFactor;
#endif
    float marker : TEXCOORD1;
};

#ifdef CROSS_CONTROL_RESOURCES
PatchFactors patch_factors(InputPatch<ControlPoint, 4> points, OutputPatch<ControlPoint, 4> outputs,
                           uint patch_id : SV_PrimitiveID)
#else
PatchFactors patch_factors(InputPatch<ControlPoint, 4> points)
#endif
{
    PatchFactors result;
    for (uint i = 0; i < OUTER_COUNT; i++)
        result.outer[i] = points[0].factor;
#if INNER_COUNT
    for (uint i = 0; i < INNER_COUNT; i++)
        result.inner[i] = points[0].factor;
#endif
#ifdef CROSS_CONTROL_RESOURCES
    result.marker = outputs[3].factor + 7.0 * patch_id;
#else
    result.marker = points[3].factor;
#endif
    return result;
}

[domain(DOMAIN)]
[partitioning(PARTITION)]
[outputtopology(TOPOLOGY)]
[outputcontrolpoints(4)]
[patchconstantfunc("patch_factors")]
ControlPoint hull_main(InputPatch<ControlPoint, 4> points, uint id : SV_OutputControlPointID)
{
    ControlPoint result = points[id];
    result.position *= 0.5;
#ifdef CROSS_CONTROL_RESOURCES
    result.factor += 2.0 * id;
#endif
    return result;
}

struct RasterVertex
{
    float4 position : SV_Position;
    float4 color : COLOR0;
};

#ifdef CROSS_CONTROL_RESOURCES
cbuffer UserConfig : register(b0)
{
    float2 shift;
    float scale;
};
#endif

[domain(DOMAIN)]
RasterVertex domain_main(PatchFactors factors, DOMAIN_COORDS uv : SV_DomainLocation,
                         const OutputPatch<ControlPoint, 4> points)
{
    RasterVertex result;
#if defined(TRIANGLE_DOMAIN)
    float2 p = points[0].position * uv.x + points[1].position * uv.y + points[2].position * uv.z;
#else
    float2 p = lerp(lerp(points[0].position, points[1].position, uv.x),
                    lerp(points[2].position, points[3].position, uv.x), uv.y);
#endif
#ifdef CROSS_CONTROL_RESOURCES
    result.position = float4(p * scale + shift, 0.5, 1);
#else
    result.position = float4(p, 0.5, 1);
#endif
    result.color = float4(factors.marker, 173.0, 29.0, 255.0) / 255.0;
    return result;
}
