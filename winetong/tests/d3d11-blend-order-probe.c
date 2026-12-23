/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(HRESULT hr, const char *step)
{
    if (SUCCEEDED(hr))
        return;
    fprintf(stderr, "WINETONG_D3D11_BLEND_ERROR step=%s hr=%08lx\n", step, (unsigned long)hr);
    exit(1);
}

static ID3DBlob *compile(const char *source, const char *profile)
{
    ID3DBlob *code = NULL, *error = NULL;
    const HRESULT hr = D3DCompile(source, strlen(source), NULL, NULL, NULL, "main", profile,
                                 D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, &code, &error);
    if (error) {
        if (FAILED(hr)) fputs(ID3D10Blob_GetBufferPointer(error), stderr);
        ID3D10Blob_Release(error);
    }
    check(hr, "compile-shader");
    return code;
}

struct draw_pass {
    ID3D11PixelShader *shader;
    ID3D11BlendState *blend;
};

static struct draw_pass create_pass(ID3D11Device *device, const char *source,
                                    D3D11_BLEND src, D3D11_BLEND dst)
{
    struct draw_pass pass;
    const D3D11_BLEND_DESC desc = { .RenderTarget = { {
        .BlendEnable = TRUE, .SrcBlend = src, .DestBlend = dst, .BlendOp = D3D11_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D11_BLEND_ZERO, .DestBlendAlpha = D3D11_BLEND_ONE, .BlendOpAlpha = D3D11_BLEND_OP_ADD,
        .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_BLUE,
    } } };
    check(ID3D11Device_CreateBlendState(device, &desc, &pass.blend), "blend-state");
    ID3DBlob *blob = compile(source, "ps_4_0");
    check(ID3D11Device_CreatePixelShader(device, ID3D10Blob_GetBufferPointer(blob),
                                       ID3D10Blob_GetBufferSize(blob), NULL, &pass.shader), "pixel-shader");
    ID3D10Blob_Release(blob);
    return pass;
}

static void draw(ID3D11DeviceContext *context, const struct draw_pass *pass, UINT start, UINT count)
{
    ID3D11DeviceContext_PSSetShader(context, pass->shader, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(context, pass->blend, NULL, ~0u);
    ID3D11DeviceContext_Draw(context, count, start);
}

static int compare(ID3D11DeviceContext *context, ID3D11Texture2D *target, ID3D11Texture2D *readback,
                   const char *mode, unsigned int triangles, float expected, float alpha, DXGI_FORMAT format)
{
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)readback, (ID3D11Resource *)target);
    D3D11_MAPPED_SUBRESOURCE mapped;
    check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)readback, 0, D3D11_MAP_READ, 0, &mapped), "map");
    float rgba[4];
    const int unorm = format == DXGI_FORMAT_R8G8B8A8_UNORM;
    if (unorm) {
        const uint8_t *bytes = mapped.pData;
        for (unsigned i = 0; i < 4; ++i)
            rgba[i] = bytes[i] / 255.0f;
    } else if (format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        const uint16_t *bits = mapped.pData;
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned exponent = (bits[i] >> 10) & 31;
            const unsigned fraction = bits[i] & 1023;
            const float value = exponent == 31 ? (fraction ? NAN : INFINITY) :
                ldexpf((float)(fraction + (exponent ? 1024 : 0)), exponent ? (int)exponent - 25 : -24);
            rgba[i] = bits[i] & 0x8000 ? -value : value;
        }
    } else {
        memcpy(rgba, mapped.pData, sizeof(rgba));
    }
    const float tolerance = unorm ? 1.0f / 255.0f : 0;
    const int match = fabsf(rgba[0] - expected) <= tolerance && fabsf(rgba[1] - 0.5f) <= tolerance &&
        fabsf(rgba[2] - expected) <= tolerance && fabsf(rgba[3] - alpha) <= tolerance;
    printf("WINETONG_D3D11_BLEND mode=%s triangles=%u rgba=%.6f,%.6f,%.6f,%.6f expected=%.6f alpha=%.6f match=%d\n",
           mode, triangles, rgba[0], rgba[1], rgba[2], rgba[3], expected, alpha, match);
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)readback, 0);
    return match;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "blend";
    const int with_depth = !strcmp(mode, "blend8-depth");
    const int unorm = with_depth || !strcmp(mode, "blend8");
    const DXGI_FORMAT format = unorm ? DXGI_FORMAT_R8G8B8A8_UNORM :
        !strcmp(mode, "blend16") ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
    static const char vertex[] =
        "void main(float3 xyz : POSITION, float2 color : COLOR, "
        "out float4 pos : SV_POSITION, out float2 tex : TEXCOORD) { pos = float4(xyz, 1); tex = color; }";
    static const char dual[] =
        "void main(float4 pos : SV_POSITION, float2 tex : TEXCOORD, "
        "out float4 src : SV_Target0, out float4 factor : SV_Target1) "
        "{ src = tex.xxxx; factor = tex.yyyy; }";
    static const char primary[] =
        "float4 main(float4 pos : SV_POSITION, float2 tex : TEXCOORD) : SV_Target0 { return tex.xxxx; }";
    static const char secondary[] =
        "float4 main(float4 pos : SV_POSITION, float2 tex : TEXCOORD) : SV_Target0 { return tex.yyyy; }";
#define TRIANGLE(z, src, factor) { -1, -1, z, src, factor }, { 3, -1, z, src, factor }, { -1, 3, z, src, factor }
    static const float vertices[][5] = {
        TRIANGLE(0.50f, 0.125f, 0.50f),
        TRIANGLE(0.25f, 0.250f, 0.75f),
        TRIANGLE(0.75f, 0.875f, 1.00f),
        TRIANGLE(0.375f, 0.250f, 1.00f),
        TRIANGLE(0.125f, 0.250f, 1.50f),
    };
#undef TRIANGLE
    static const float clear[] = { 0.25f, 0.5f, 0.25f, 0.75f };
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION,
                           &device, NULL, &context), "device");

    D3D11_TEXTURE2D_DESC texture = { .Width = 1, .Height = 1, .MipLevels = 1, .ArraySize = 1,
        .Format = format, .SampleDesc.Count = 1, .BindFlags = D3D11_BIND_RENDER_TARGET };
    UINT support;
    check(ID3D11Device_CheckFormatSupport(device, texture.Format, &support), "format-support");
    printf("WINETONG_D3D11_BLEND_FORMAT format=%u support=%08x\n", texture.Format, support);
    if (!(support & D3D11_FORMAT_SUPPORT_BLENDABLE)) {
        ID3D11DeviceContext_Release(context);
        ID3D11Device_Release(device);
        return 77;
    }
    ID3D11Texture2D *target, *readback;
    ID3D11RenderTargetView *rtv;
    check(ID3D11Device_CreateTexture2D(device, &texture, NULL, &target), "render-target");
    check(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv), "render-target-view");
    texture.Usage = D3D11_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateTexture2D(device, &texture, NULL, &readback), "readback");

    ID3D11DepthStencilView *dsv = NULL;
    if (with_depth) {
        const D3D11_TEXTURE2D_DESC depth = { .Width = 1, .Height = 1, .MipLevels = 1, .ArraySize = 1,
            .Format = DXGI_FORMAT_D32_FLOAT, .SampleDesc.Count = 1, .BindFlags = D3D11_BIND_DEPTH_STENCIL };
        const D3D11_DEPTH_STENCIL_DESC tests = { .DepthEnable = TRUE,
            .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL, .DepthFunc = D3D11_COMPARISON_LESS };
        ID3D11Texture2D *depth_image;
        ID3D11DepthStencilState *depth_state;
        check(ID3D11Device_CreateTexture2D(device, &depth, NULL, &depth_image), "depth-image");
        check(ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth_image, NULL, &dsv), "depth-view");
        check(ID3D11Device_CreateDepthStencilState(device, &tests, &depth_state), "depth-state");
        ID3D11DeviceContext_OMSetDepthStencilState(context, depth_state, 0);
        ID3D11DepthStencilState_Release(depth_state);
        ID3D11Texture2D_Release(depth_image);
    }

    const D3D11_BUFFER_DESC buffer = { .ByteWidth = sizeof(vertices), .BindFlags = D3D11_BIND_VERTEX_BUFFER };
    const D3D11_SUBRESOURCE_DATA data = { .pSysMem = vertices };
    ID3D11Buffer *input;
    check(ID3D11Device_CreateBuffer(device, &buffer, &data, &input), "vertex-buffer");
    ID3DBlob *code = compile(vertex, "vs_4_0");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        { .SemanticName = "POSITION", .Format = DXGI_FORMAT_R32G32B32_FLOAT },
        { .SemanticName = "COLOR", .Format = DXGI_FORMAT_R32G32_FLOAT, .AlignedByteOffset = 3 * sizeof(float) },
    };
    ID3D11InputLayout *layout;
    ID3D11VertexShader *vs;
    check(ID3D11Device_CreateInputLayout(device, elements, 2, ID3D10Blob_GetBufferPointer(code),
                                       ID3D10Blob_GetBufferSize(code), &layout), "input-layout");
    check(ID3D11Device_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(code),
                                        ID3D10Blob_GetBufferSize(code), NULL, &vs), "vertex-shader");
    ID3D10Blob_Release(code);
    const D3D11_RASTERIZER_DESC raster = { .FillMode = D3D11_FILL_SOLID,
        .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE };
    ID3D11RasterizerState *rs;
    check(ID3D11Device_CreateRasterizerState(device, &raster, &rs), "rasterizer");
    const D3D11_VIEWPORT viewport = { .Width = 1, .Height = 1, .MaxDepth = 1 };
    const UINT stride = sizeof(vertices[0]), offset = 0;
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &input, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_RSSetState(context, rs);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, dsv);

    const struct draw_pass native = create_pass(device, dual, D3D11_BLEND_ONE, D3D11_BLEND_SRC1_COLOR);
    const struct draw_pass multiply = create_pass(device, secondary, D3D11_BLEND_ZERO, D3D11_BLEND_SRC_COLOR);
    const struct draw_pass add = create_pass(device, primary, D3D11_BLEND_ONE, D3D11_BLEND_ONE);
    int passed = 1;
    for (UINT triangles = 1; !with_depth && triangles <= 2; ++triangles) {
        const UINT count = triangles * 3;
        const float ordered = triangles == 1 ? 0.25f : 0.4375f;
        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
        draw(context, &native, 0, count);
        passed &= compare(context, target, readback, "native", triangles, ordered, 0.75f, format);

        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
        draw(context, &multiply, 0, count);
        draw(context, &add, 0, count);
        passed &= compare(context, target, readback, "whole-draw", triangles,
                          triangles == 1 ? ordered : 0.46875f, 0.75f, format);

        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
        for (UINT start = 0; start < count; start += 3) {
            draw(context, &multiply, start, 3);
            draw(context, &add, start, 3);
        }
        passed &= compare(context, target, readback, "ordered", triangles, ordered, 0.75f, format);
    }
    if (!with_depth) {
        static const struct {
            const char *name;
            D3D11_BLEND_OP rgb, alpha;
            float expected_rgb, expected_alpha;
        } cases[] = {
            { "add-reverse", D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_REV_SUBTRACT, 0.4375f, 0.3125f },
            { "subtract-add", D3D11_BLEND_OP_SUBTRACT, D3D11_BLEND_OP_ADD, 0.0625f, 0.8125f },
            { "reverse-subtract", D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_SUBTRACT, -0.0625f, -0.3125f },
        };
        D3D11_BLEND_DESC desc;
        ID3D11BlendState_GetDesc(native.blend, &desc);
        D3D11_RENDER_TARGET_BLEND_DESC *rt = &desc.RenderTarget[0];
        rt->RenderTargetWriteMask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
        rt->SrcBlendAlpha = D3D11_BLEND_ONE;
        rt->DestBlendAlpha = D3D11_BLEND_SRC1_ALPHA;
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            struct draw_pass pass = { .shader = native.shader };
            rt->BlendOp = cases[i].rgb;
            rt->BlendOpAlpha = cases[i].alpha;
            check(ID3D11Device_CreateBlendState(device, &desc, &pass.blend), "mixed-blend-operations");
            ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
            draw(context, &pass, 3, 3);
            passed &= compare(context, target, readback, cases[i].name, 1,
                              unorm ? fmaxf(0, cases[i].expected_rgb) : cases[i].expected_rgb,
                              unorm ? fmaxf(0, cases[i].expected_alpha) : cases[i].expected_alpha, format);
            ID3D11BlendState_Release(pass.blend);
        }
    }
    if (with_depth) {
        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
        ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH, 0.60f, 0);
        draw(context, &native, 0, 9);
        draw(context, &add, 9, 3);
        passed &= compare(context, target, readback, "depth-continuity", 3, 0.4375f, 0.75f, format);
    }
    if (unorm) {
        const struct draw_pass clamped = create_pass(device, dual, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_ONE);
        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
        draw(context, &clamped, 12, 3);
        passed &= compare(context, target, readback, "clamped-factor", 1, 0.5f, 0.75f, format);
        ID3D11BlendState_Release(clamped.blend);
        ID3D11PixelShader_Release(clamped.shader);
    }
    printf("WINETONG_D3D11_BLEND_RESULT bits=%u status=%d\n", (unsigned int)(sizeof(void *) * 8), !passed);
    ID3D11DeviceContext_ClearState(context);
    ID3D11BlendState_Release(native.blend);
    ID3D11BlendState_Release(multiply.blend);
    ID3D11BlendState_Release(add.blend);
    ID3D11PixelShader_Release(native.shader);
    ID3D11PixelShader_Release(multiply.shader);
    ID3D11PixelShader_Release(add.shader);
    ID3D11RasterizerState_Release(rs);
    ID3D11VertexShader_Release(vs);
    ID3D11InputLayout_Release(layout);
    ID3D11Buffer_Release(input);
    if (dsv) ID3D11DepthStencilView_Release(dsv);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(readback);
    ID3D11Texture2D_Release(target);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !passed;
}
