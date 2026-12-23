/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#include "d3d11-viewport.dxbc.h"

enum { WIDTH = 32, HEIGHT = 16, FRAMES = 3 };

static void check(HRESULT result, const char *operation)
{
    if (FAILED(result)) {
        fprintf(stderr, "WINETONG_D3D11_VIEWPORT_ERROR step=%s hr=%08lx\n", operation, (unsigned long)result);
        exit(1);
    }
}

int main(void)
{
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL actual;
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &requested, 1,
        D3D11_SDK_VERSION, &device, &actual, &context), "device");

    if (actual != requested)
        return 1;

    D3D11_TEXTURE2D_DESC texture = {
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    ID3D11Texture2D *target, *readback;
    check(ID3D11Device_CreateTexture2D(device, &texture, NULL, &target), "target");
    texture.Usage = D3D11_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateTexture2D(device, &texture, NULL, &readback), "readback");
    ID3D11RenderTargetView *rtv;
    check(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv), "view");
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    const D3D11_RASTERIZER_DESC raster_info = {
        .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
        .DepthClipEnable = TRUE, .ScissorEnable = TRUE,
    };
    ID3D11RasterizerState *raster;
    check(ID3D11Device_CreateRasterizerState(device, &raster_info, &raster), "rasterizer");
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11VertexShader *vs;
    ID3D11GeometryShader *gs;
    ID3D11PixelShader *ps;
    check(ID3D11Device_CreateVertexShader(device, viewport_vs, sizeof(viewport_vs), NULL, &vs), "vertex");
    check(ID3D11Device_CreateGeometryShader(device, viewport_gs, sizeof(viewport_gs), NULL, &gs), "geometry");
    check(ID3D11Device_CreatePixelShader(device, viewport_ps, sizeof(viewport_ps), NULL, &ps), "pixel");
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_GSSetShader(context, gs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);

    unsigned differences = 0;
    for (unsigned frame = 0; frame < FRAMES; ++frame) {
        const D3D11_VIEWPORT viewport[] = {
            {1 + frame, 1, 14, 12, 0, 1}, {16, 2 + frame, 14, 10, 0, 1},
        };
        const D3D11_RECT scissor[] = {
            {3 + frame, 3, 12 + frame, 10}, {19, 4 + frame, 27, 11 + frame},
        };
        const float clear[] = {0, 0, 0, 1};
        ID3D11DeviceContext_RSSetViewports(context, 2, viewport);
        ID3D11DeviceContext_RSSetScissorRects(context, 2, scissor);
        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
        ID3D11DeviceContext_Draw(context, 6, 0);
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)readback, (ID3D11Resource *)target);
        D3D11_MAPPED_SUBRESOURCE map;
        check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)readback, 0, D3D11_MAP_READ, 0, &map), "map");
        unsigned frame_differences = 0;
        for (int y = 0; y < HEIGHT; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                const uint8_t *rgba = (const uint8_t *)map.pData + y * map.RowPitch + x * 4;
                const bool in_first_view = x >= scissor[0].left && x < scissor[0].right &&
                    y >= scissor[0].top && y < scissor[0].bottom;
                const bool in_second_view = x >= scissor[1].left && x < scissor[1].right &&
                    y >= scissor[1].top && y < scissor[1].bottom;
                frame_differences += rgba[0] != (in_first_view || in_second_view) * 255 || rgba[1] != 0 ||
                    rgba[2] != 0 || rgba[3] != 255;
            }
        }
        printf("WINETONG_D3D11_VIEWPORT frame=%u level=%04x differences=%u\n", frame, (unsigned)actual, frame_differences);
        fflush(stdout);
        differences += frame_differences;
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)readback, 0);
    }
    printf("WINETONG_D3D11_VIEWPORT_RESULT frames=%u differences=%u\n", FRAMES, differences);
    ID3D11DeviceContext_ClearState(context);
    ID3D11PixelShader_Release(ps);
    ID3D11GeometryShader_Release(gs);
    ID3D11VertexShader_Release(vs);
    ID3D11RasterizerState_Release(raster);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(readback);
    ID3D11Texture2D_Release(target);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return differences != 0;
}
