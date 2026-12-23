/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d11-level-11-1.dxbc.h"

enum { WIDTH = 4, HEIGHT = 4, VERTICES = 3 };

static void check(HRESULT hr, const char *step)
{
    if (FAILED(hr)) {
        fprintf(stderr, "WINETONG_D3D11_1_ERROR step=%s hr=%08lx\n", step, (unsigned long)hr);
        exit(1);
    }
}

static uint8_t apply_logic(unsigned table, uint8_t source, uint8_t dest)
{
    uint8_t result = 0;
    for (unsigned bit = 0; bit < 8; bit++) {
        unsigned pair = (((source >> bit) & 1u) << 1) | ((dest >> bit) & 1u);
        result |= ((table >> pair) & 1u) << bit;
    }
    return result;
}

static unsigned check_logic(ID3D11Device1 *device, ID3D11DeviceContext *context,
                            DXGI_FORMAT format, ID3D11PixelShader *pixel)
{
    static const struct {
        D3D11_LOGIC_OP operation;
        unsigned truth_table;
    } cases[] = {
        { D3D11_LOGIC_OP_CLEAR, 0x0 }, { D3D11_LOGIC_OP_SET, 0xf },
        { D3D11_LOGIC_OP_COPY, 0xc }, { D3D11_LOGIC_OP_COPY_INVERTED, 0x3 },
        { D3D11_LOGIC_OP_NOOP, 0xa }, { D3D11_LOGIC_OP_INVERT, 0x5 },
        { D3D11_LOGIC_OP_AND, 0x8 }, { D3D11_LOGIC_OP_NAND, 0x7 },
        { D3D11_LOGIC_OP_OR, 0xe }, { D3D11_LOGIC_OP_NOR, 0x1 },
        { D3D11_LOGIC_OP_XOR, 0x6 }, { D3D11_LOGIC_OP_EQUIV, 0x9 },
        { D3D11_LOGIC_OP_AND_REVERSE, 0x4 }, { D3D11_LOGIC_OP_AND_INVERTED, 0x2 },
        { D3D11_LOGIC_OP_OR_REVERSE, 0xd }, { D3D11_LOGIC_OP_OR_INVERTED, 0xb },
    };
    const uint8_t initial[] = { 0x81, 0x24, 0xb5, 0xef };
    const uint8_t first[] = { 0x36, 0x81, 0xca, 0x12 };
    const uint8_t second[] = { 0xe5, 0xac, 0x43, 0xb7 };
    float clear[4];
    for (unsigned ch = 0; ch < 4; ch++)
        clear[ch] = initial[ch] / (format == DXGI_FORMAT_R8G8B8A8_UNORM ? 255.0f : 1.0f);

    D3D11_TEXTURE2D_DESC info = {
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = format, .SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    ID3D11Texture2D *texture, *staging;
    ID3D11RenderTargetView *target;
    check(ID3D11Device1_CreateTexture2D(device, &info, NULL, &texture), "logic-target");
    check(ID3D11Device1_CreateRenderTargetView(device, (ID3D11Resource *)texture, NULL, &target), "logic-view");
    info.Usage = D3D11_USAGE_STAGING;
    info.BindFlags = 0;
    info.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device1_CreateTexture2D(device, &info, NULL, &staging), "logic-staging");
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &target, NULL);
    ID3D11DeviceContext_PSSetShader(context, pixel, NULL, 0);

    unsigned mismatches = 0;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const D3D11_BLEND_DESC1 blend = {
            .RenderTarget = {{
                .LogicOpEnable = TRUE, .LogicOp = cases[i].operation,
                .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO,
                .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO,
                .BlendOp = D3D11_BLEND_OP_ADD, .BlendOpAlpha = D3D11_BLEND_OP_ADD,
                .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED |
                    D3D11_COLOR_WRITE_ENABLE_BLUE | D3D11_COLOR_WRITE_ENABLE_ALPHA,
            }},
        };
        ID3D11BlendState1 *state;
        check(ID3D11Device1_CreateBlendState1(device, &blend, &state), "logic-blend");
        ID3D11DeviceContext_OMSetBlendState(context, (ID3D11BlendState *)state, NULL, ~0u);
        ID3D11DeviceContext_ClearRenderTargetView(context, target, clear);
        /* Two overlapping primitives in one draw test per-fragment ordering. */
        ID3D11DeviceContext_Draw(context, 2 * VERTICES, 0);
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
        D3D11_MAPPED_SUBRESOURCE map;
        check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map), "logic-map");

        uint8_t expected[4];
        for (unsigned ch = 0; ch < 4; ch++) {
            unsigned table = cases[i].truth_table;
            expected[ch] = ch == 1 ? initial[ch] :
                apply_logic(table, second[ch], apply_logic(table, first[ch], initial[ch]));
        }
        unsigned wrong = 0;
        for (unsigned y = 0; y < HEIGHT; y++) {
            const uint8_t *row = (const uint8_t *)map.pData + y * map.RowPitch;
            for (unsigned x = 0; x < WIDTH; x++)
                wrong += memcmp(row + x * 4, expected, sizeof(expected)) != 0;
        }
        printf("WINETONG_D3D11_1_LOGIC format=%u op=%u pixels=%u mismatch=%u\n",
               format, cases[i].operation, WIDTH * HEIGHT, wrong);
        mismatches += wrong;
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        ID3D11BlendState1_Release(state);
    }

    ID3D11DeviceContext_OMSetBlendState(context, NULL, NULL, ~0u);
    ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
    ID3D11Texture2D_Release(staging);
    ID3D11RenderTargetView_Release(target);
    ID3D11Texture2D_Release(texture);
    return mismatches;
}

static unsigned check_vertex_uav(ID3D11Device *device, ID3D11DeviceContext *context)
{
    const uint32_t zero[1 + VERTICES] = { 0 };
    const D3D11_SUBRESOURCE_DATA data = { .pSysMem = zero };
    D3D11_BUFFER_DESC info = {
        .ByteWidth = sizeof(zero), .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
    };
    const D3D11_UNORDERED_ACCESS_VIEW_DESC view_info = {
        .Format = DXGI_FORMAT_R32_TYPELESS, .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = { .NumElements = 1 + VERTICES, .Flags = D3D11_BUFFER_UAV_FLAG_RAW },
    };
    ID3D11Buffer *buffer, *staging;
    ID3D11UnorderedAccessView *view;
    ID3D11VertexShader *shader;
    check(ID3D11Device_CreateBuffer(device, &info, &data, &buffer), "vertex-uav-buffer");
    check(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)buffer, &view_info, &view), "vertex-uav-view");
    info.Usage = D3D11_USAGE_STAGING;
    info.BindFlags = info.MiscFlags = 0;
    info.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateBuffer(device, &info, NULL, &staging), "vertex-uav-staging");
    check(ID3D11Device_CreateVertexShader(device, fl11_1_uav_vs, sizeof(fl11_1_uav_vs), NULL, &shader), "vertex-uav-shader");
    ID3D11DeviceContext_VSSetShader(context, shader, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, NULL, NULL, 0);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 0, NULL, NULL, 1, 1, &view, NULL);
    ID3D11DeviceContext_Draw(context, VERTICES, 0);
    ID3D11UnorderedAccessView *empty = NULL;
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 0, NULL, NULL, 1, 1, &empty, NULL);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)buffer);
    D3D11_MAPPED_SUBRESOURCE map;
    check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map), "vertex-uav-map");

    const uint32_t *result = map.pData;
    uint32_t seen = 0;
    for (unsigned i = 1; i <= VERTICES; i++) {
        if (result[i] > 0 && result[i] <= VERTICES)
            seen |= 1u << (result[i] - 1);
    }
    const unsigned mismatch = result[0] != VERTICES || seen != (1u << VERTICES) - 1;
    printf("WINETONG_D3D11_1_VERTEX_UAV counter=%u tickets=%u,%u,%u mismatch=%u\n",
           result[0], result[1], result[2], result[3], mismatch);
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    ID3D11VertexShader_Release(shader);
    ID3D11UnorderedAccessView_Release(view);
    ID3D11Buffer_Release(staging);
    ID3D11Buffer_Release(buffer);
    return mismatch;
}

int main(int argc, char **argv)
{
    const bool logic_only = argc == 2 && !strcmp(argv[1], "--logic");
    const D3D_FEATURE_LEVEL requested = logic_only ? D3D_FEATURE_LEVEL_11_0 : D3D_FEATURE_LEVEL_11_1;
    D3D_FEATURE_LEVEL level = 0;
    ID3D11Device *device;
    ID3D11Device1 *device1;
    ID3D11DeviceContext *context;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &requested, 1,
                                 D3D11_SDK_VERSION, &device, &level, &context);
    printf("WINETONG_D3D11_1_DEVICE bits=%zu actual=%04x hr=%08lx\n",
           sizeof(void *) * 8, (unsigned)level, (unsigned long)hr);
    if (FAILED(hr) || level != requested)
        return 1;
    check(ID3D11Device_QueryInterface(device, &IID_ID3D11Device1, (void **)&device1), "device1");
    D3D11_FEATURE_DATA_D3D11_OPTIONS options;
    check(ID3D11Device_CheckFeatureSupport(device, D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)), "options");
    if (!options.OutputMergerLogicOp)
        return 1;

    const D3D11_VIEWPORT viewport = { 0, 0, WIDTH, HEIGHT, 0, 1 };
    const D3D11_RASTERIZER_DESC raster_info = {
        .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE,
    };
    ID3D11RasterizerState *raster;
    ID3D11VertexShader *vertex;
    ID3D11PixelShader *uint_pixel, *unorm_pixel;
    check(ID3D11Device_CreateRasterizerState(device, &raster_info, &raster), "raster");
    check(ID3D11Device_CreateVertexShader(device, fl11_1_vs, sizeof(fl11_1_vs), NULL, &vertex), "vertex");
    check(ID3D11Device_CreatePixelShader(device, fl11_1_uint_ps, sizeof(fl11_1_uint_ps), NULL, &uint_pixel), "uint-pixel");
    check(ID3D11Device_CreatePixelShader(device, fl11_1_unorm_ps, sizeof(fl11_1_unorm_ps), NULL, &unorm_pixel), "unorm-pixel");
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vertex, NULL, 0);

    unsigned logic_uint = check_logic(device1, context, DXGI_FORMAT_R8G8B8A8_UINT, uint_pixel);
    unsigned logic_unorm = check_logic(device1, context, DXGI_FORMAT_R8G8B8A8_UNORM, unorm_pixel);
    unsigned vertex_uav = 0;
    if (logic_only) {
        printf("WINETONG_D3D11_1_LOGIC_RESULT bits=%zu actual=%04x logic_uint=%u logic_unorm=%u\n",
               sizeof(void *) * 8, (unsigned)level, logic_uint, logic_unorm);
    } else {
        vertex_uav = check_vertex_uav(device, context);
        printf("WINETONG_D3D11_1_RESULT bits=%zu actual=%04x logic_uint=%u logic_unorm=%u vertex_uav=%u\n",
               sizeof(void *) * 8, (unsigned)level, logic_uint, logic_unorm, vertex_uav);
    }
    ID3D11DeviceContext_ClearState(context);
    ID3D11PixelShader_Release(unorm_pixel);
    ID3D11PixelShader_Release(uint_pixel);
    ID3D11VertexShader_Release(vertex);
    ID3D11RasterizerState_Release(raster);
    ID3D11Device1_Release(device1);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return (logic_uint || logic_unorm || vertex_uav) ? 1 : 0;
}
