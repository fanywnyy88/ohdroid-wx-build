/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d11-multistream-shader.h"
#include "d3d11-multistream-raster-shader.h"
#include "d3d11-stream-shader.h"

enum { vertex_count = 3 };

static HRESULT compile_shader(const char *source, const char *profile, ID3DBlob **shader)
{
    ID3DBlob *errors = NULL;
    HRESULT hr = D3DCompile(source, strlen(source), NULL, NULL, NULL, "main", profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, shader, &errors);
    if (errors) {
        if (FAILED(hr)) fprintf(stderr, "%s\n", (const char *)ID3D10Blob_GetBufferPointer(errors));
        ID3D10Blob_Release(errors);
    }
    return hr;
}

static int check_d3d10_statistics(ID3D10Query *query)
{
    D3D11_QUERY_DATA_PIPELINE_STATISTICS statistics, untouched;
    memset(&untouched, 0x55, sizeof(untouched));
    statistics = untouched;
    const UINT documented = sizeof(D3D10_QUERY_DATA_PIPELINE_STATISTICS);
    const UINT reported = ID3D10Query_GetDataSize(query);
    const HRESULT wrong_size = ID3D10Query_GetData(query, &statistics, documented, 0);
    const int unchanged = !memcmp(&statistics, &untouched, sizeof(statistics));
    const ULONGLONG deadline = GetTickCount64() + 5000;
    HRESULT hr;
    while ((hr = ID3D10Query_GetData(query, &statistics, sizeof(statistics), 0)) == S_FALSE &&
           GetTickCount64() < deadline)
        Sleep(1);
    const int match = reported == sizeof(statistics) && wrong_size == E_INVALIDARG && unchanged && hr == S_OK &&
        statistics.IAVertices == 6 && statistics.IAPrimitives == 2 && statistics.VSInvocations == 6 &&
        statistics.GSInvocations == 0 && statistics.GSPrimitives == 0 && statistics.CInvocations == 2 &&
        statistics.CPrimitives == 2 && statistics.PSInvocations >= 4 && statistics.HSInvocations == 0 &&
        statistics.DSInvocations == 0 && statistics.CSInvocations == 0;
    printf("WINETONG_D3D10_QUERY_DRAW bits=%u documented=%u reported=%u documented_hr=%08lx hr=%08lx"
           " ia=%llu primitives=%llu vs=%llu clip_input=%llu clip_output=%llu ps=%llu match=%d\n",
           (unsigned)(sizeof(void *) * 8), documented, reported, (unsigned long)wrong_size, (unsigned long)hr,
           statistics.IAVertices, statistics.IAPrimitives, statistics.VSInvocations,
           statistics.CInvocations, statistics.CPrimitives, statistics.PSInvocations, match);
    return match;
}

static int draw_d3d10(ID3D10Device1 *device, int statistics)
{
    static const char vertex[] =
        "float4 main(uint i : SV_VertexID) : SV_Position {"
        "return float4(i == 0 ? float2(-1,-1) : (i == 1 ? float2(3,-1) : float2(-1,3)),0,1); }";
    static const char query_vertex[] =
        "float4 main(uint i : SV_VertexID) : SV_Position {"
        "float x = (i == 1 || i == 3) ? 0.875 : (i == 4 ? 0.625 : -0.875);"
        "float y = (i == 2 || i >= 4) ? 0.875 : -0.875;"
        "return float4(x,y,0,1); }";
    static const char pixel[] = "float4 main() : SV_Target { return float4(1,0,1,1); }";
    D3D10_TEXTURE2D_DESC texture = { .Width = 2, .Height = 2, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1, .BindFlags = D3D10_BIND_RENDER_TARGET };
    ID3D10Texture2D *target = NULL, *readback = NULL;
    ID3D10RenderTargetView *view = NULL;
    ID3D10VertexShader *vs = NULL;
    ID3D10PixelShader *ps = NULL;
    ID3D10RasterizerState *state = NULL;
    ID3D10Query *query = NULL;
    ID3DBlob *vs_code = NULL, *ps_code = NULL;
    const char *step = "complete";
    HRESULT hr;
    int match = 0;

#define CHECK_DRAW(label, call) do { step = label; if (FAILED(hr = (call))) goto done; } while (0)
    CHECK_DRAW("render-target", ID3D10Device1_CreateTexture2D(device, &texture, NULL, &target));
    CHECK_DRAW("view", ID3D10Device1_CreateRenderTargetView(device, (ID3D10Resource *)target, NULL, &view));
    texture.Usage = D3D10_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    CHECK_DRAW("readback", ID3D10Device1_CreateTexture2D(device, &texture, NULL, &readback));
    CHECK_DRAW("vertex-compile", compile_shader(statistics ? query_vertex : vertex, "vs_4_0", &vs_code));
    CHECK_DRAW("vertex", ID3D10Device1_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(vs_code),
                                 ID3D10Blob_GetBufferSize(vs_code), &vs));
    CHECK_DRAW("pixel-compile", compile_shader(pixel, "ps_4_0", &ps_code));
    CHECK_DRAW("pixel", ID3D10Device1_CreatePixelShader(device, ID3D10Blob_GetBufferPointer(ps_code),
                                ID3D10Blob_GetBufferSize(ps_code), &ps));
    const D3D10_RASTERIZER_DESC raster = { .FillMode = D3D10_FILL_SOLID, .CullMode = D3D10_CULL_NONE,
        .DepthClipEnable = TRUE };
    CHECK_DRAW("rasterizer", ID3D10Device1_CreateRasterizerState(device, &raster, &state));
    const D3D10_VIEWPORT viewport = { .Width = 2, .Height = 2, .MaxDepth = 1 };
    ID3D10Device1_RSSetState(device, state);
    ID3D10Device1_RSSetViewports(device, 1, &viewport);
    ID3D10Device1_IASetPrimitiveTopology(device, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D10Device1_VSSetShader(device, vs);
    ID3D10Device1_PSSetShader(device, ps);
    ID3D10Device1_OMSetRenderTargets(device, 1, &view, NULL);
    if (statistics) {
        const D3D10_QUERY_DESC desc = { .Query = D3D10_QUERY_PIPELINE_STATISTICS };
        CHECK_DRAW("query-create", ID3D10Device1_CreateQuery(device, &desc, &query));
        ID3D10Query_Begin(query);
    }
    ID3D10Device1_Draw(device, statistics ? 6 : 3, 0);
    if (query)
        ID3D10Query_End(query);
    ID3D10Device1_CopyResource(device, (ID3D10Resource *)readback, (ID3D10Resource *)target);
    D3D10_MAPPED_TEXTURE2D mapped;
    CHECK_DRAW("map", ID3D10Texture2D_Map(readback, 0, D3D10_MAP_READ, 0, &mapped));
    match = 1;
    for (unsigned y = 0; y < 2; ++y) {
        const unsigned char *row = (const unsigned char *)mapped.pData + y * mapped.RowPitch;
        for (unsigned x = 0; x < 2; ++x) {
            static const unsigned char expected[] = { 255, 0, 255, 255 };
            match &= memcmp(row + 4 * x, expected, sizeof(expected)) == 0;
        }
    }
    ID3D10Texture2D_Unmap(readback, 0);
    if (query)
        match &= check_d3d10_statistics(query);
    step = "complete";
done:
    printf("WINETONG_D3D10_DRAW bits=%u step=%s hr=%08lx pixels=4 match=%d\n",
        (unsigned)(sizeof(void *) * 8), step, (unsigned long)hr, match);
    ID3D10Device1_ClearState(device);
    if (query) ID3D10Query_Release(query);
    if (state) ID3D10RasterizerState_Release(state);
    if (ps) ID3D10PixelShader_Release(ps);
    if (vs) ID3D10VertexShader_Release(vs);
    if (ps_code) ID3D10Blob_Release(ps_code);
    if (vs_code) ID3D10Blob_Release(vs_code);
    if (view) ID3D10RenderTargetView_Release(view);
    if (readback) ID3D10Texture2D_Release(readback);
    if (target) ID3D10Texture2D_Release(target);
#undef CHECK_DRAW
    return !match;
}

static int probe_d3d10(D3D10_FEATURE_LEVEL1 requested, int statistics)
{
    typedef HRESULT (WINAPI *CreateDevice1)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT,
            D3D10_FEATURE_LEVEL1, UINT, ID3D10Device1 **);
    ID3D10Device1 *device = NULL;
    HMODULE module = LoadLibraryA("d3d10_1.dll");
    CreateDevice1 create = module ? (CreateDevice1)(void *)
        GetProcAddress(module, "D3D10CreateDevice1") : NULL;
    const HRESULT hr = create ? create(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0,
            requested, D3D10_1_SDK_VERSION, &device) : E_FAIL;
    const D3D10_FEATURE_LEVEL1 level = device ? ID3D10Device1_GetFeatureLevel(device) : 0;
    printf("WINETONG_D3D10_DEVICE requested=%04x actual=%04x hr=%08lx\n",
        (unsigned int)requested, (unsigned int)level, (unsigned long)hr);
    const int result = FAILED(hr) || level != requested || draw_d3d10(device, statistics);
    if (device) ID3D10Device1_Release(device);
    if (module) FreeLibrary(module);
    return result;
}

static HRESULT wait_for_query(ID3D11DeviceContext *context, ID3D11Query *query,
                              void *result, UINT size, UINT flags)
{
    const ULONGLONG deadline = GetTickCount64() + 5000;
    HRESULT hr;
    do {
        hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query, result, size, flags);
        if (hr != S_FALSE)
            return hr;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
}

static HRESULT capture_stream(ID3D11Device *device, ID3D11DeviceContext *context,
                              const void *bytecode, SIZE_T size, ID3D11Buffer *readback, ID3D11Buffer *stream,
                              const float vertices[3][4], int lower_level, const char *label)
{
    D3D11_SO_DECLARATION_ENTRY declaration = { .SemanticName = "SV_POSITION", .ComponentCount = 4 };
    const D3D11_QUERY_DESC statistics = { .Query = D3D11_QUERY_SO_STATISTICS };
    const D3D11_QUERY_DESC multi_stream = { .Query = D3D11_QUERY_SO_STATISTICS_STREAM1 };
    ID3D11GeometryShader *geometry = NULL;
    ID3D11Query *query = NULL;
    D3D11_QUERY_DATA_SO_STATISTICS counts = { 0 };
    D3D11_MAPPED_SUBRESOURCE mapped;
    const UINT stride = sizeof(vertices[0]);
    UINT offset = 0;
    HRESULT hr;

    if (lower_level) {
        hr = ID3D11Device_CreateQuery(device, &multi_stream, NULL);
        if (hr != E_INVALIDARG) return E_FAIL;
        declaration.Stream = 1;
        hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(device, bytecode, size, &declaration, 1, &stride, 1,
                D3D11_SO_NO_RASTERIZED_STREAM, NULL, NULL);
        if (hr != E_INVALIDARG) return E_FAIL;
        declaration.Stream = 0;
    }

    hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(device, bytecode, size, &declaration, 1, &stride, 1,
            D3D11_SO_NO_RASTERIZED_STREAM, NULL, &geometry);
    if (FAILED(hr)) goto done;
    if (FAILED(hr = ID3D11Device_CreateQuery(device, &statistics, &query))) goto done;

    const float empty[3][4] = { 0 };
    ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)stream, 0, NULL, empty, 0, 0);
    ID3D11DeviceContext_GSSetShader(context, geometry, NULL, 0);
    ID3D11DeviceContext_SOSetTargets(context, 1, &stream, &offset);
    ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_Draw(context, 3, 0);
    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_SOSetTargets(context, 0, NULL, NULL);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)readback, (ID3D11Resource *)stream);
    ID3D11DeviceContext_Flush(context);

    hr = wait_for_query(context, query, &counts, sizeof(counts), 0);
    if (hr != S_OK)
        goto done;
    if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)readback, 0,
                    D3D11_MAP_READ, 0, &mapped))) goto done;
    int matches = memcmp(mapped.pData, vertices, 3 * sizeof(vertices[0])) == 0;
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)readback, 0);
    printf("WINETONG_D3D11_STREAM vertices=%llu needed=%llu match=%d case=%s\n",
           (unsigned long long)counts.NumPrimitivesWritten, (unsigned long long)counts.PrimitivesStorageNeeded,
           matches, label);
    hr = matches && counts.NumPrimitivesWritten == 3 && counts.PrimitivesStorageNeeded == 3 ? S_OK : E_FAIL;
done:
    if (query) ID3D11Query_Release(query);
    if (geometry) ID3D11GeometryShader_Release(geometry);
    return hr;
}

enum { raster_width = 4, raster_height = 2 };

struct raster_target {
    ID3D11Texture2D *texture, *readback;
    ID3D11RenderTargetView *view;
    ID3D11PixelShader *shader;
};

static HRESULT create_raster_target(ID3D11Device *device, struct raster_target *target)
{
    static const char pixel[] = "float4 main() : SV_Target { return float4(1,1,0,1); }";
    D3D11_TEXTURE2D_DESC texture = { .Width = raster_width, .Height = raster_height, .MipLevels = 1,
        .ArraySize = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1,
        .BindFlags = D3D11_BIND_RENDER_TARGET };
    HRESULT hr = ID3D11Device_CreateTexture2D(device, &texture, NULL, &target->texture);
    if (FAILED(hr)) return hr;
    hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target->texture, NULL, &target->view);
    if (FAILED(hr)) return hr;
    texture.Usage = D3D11_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(device, &texture, NULL, &target->readback);
    if (FAILED(hr)) return hr;
    ID3DBlob *code = NULL;
    hr = compile_shader(pixel, "ps_5_0", &code);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreatePixelShader(device, ID3D10Blob_GetBufferPointer(code),
            ID3D10Blob_GetBufferSize(code), NULL, &target->shader);
    if (code) ID3D10Blob_Release(code);
    return hr;
}

static HRESULT check_raster_target(ID3D11DeviceContext *context, const struct raster_target *target, int full_target)
{
    ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)target->readback,
                                    (ID3D11Resource *)target->texture);
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)target->readback, 0,
                                        D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return hr;
    int match = 1;
    for (UINT y = 0; y < raster_height; ++y) {
        const unsigned char *row = (const unsigned char *)mapped.pData + y * mapped.RowPitch;
        for (UINT x = 0; x < raster_width; ++x) {
            const int drawn = full_target || (y == 0 && x == 2);
            const uint8_t expected[] = { drawn ? 255 : 0, drawn ? 255 : 0, drawn ? 0 : 255, 255 };
            if (memcmp(row + x * 4, expected, sizeof(expected))) {
                const unsigned char *pixel = row + x * 4;
                printf("WINETONG_D3D11_MULTISTREAM_PIXEL x=%u y=%u color=%u,%u,%u,%u\n",
                       x, y, pixel[0], pixel[1], pixel[2], pixel[3]);
                match = 0;
            }
        }
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)target->readback, 0);
    printf("%s pixels=%u match=%d\n",
           full_target ? "WINETONG_D3D11_DRAW_AUTO_RASTER" : "WINETONG_D3D11_MULTISTREAM_RASTER",
           raster_width * raster_height, match);
    return match ? S_OK : E_FAIL;
}

static HRESULT draw_auto(ID3D11Device *device, ID3D11DeviceContext *context, ID3DBlob *code,
                         ID3D11Buffer *stream, const struct raster_target *target, int statistics)
{
    const D3D11_SO_DECLARATION_ENTRY declaration = { .SemanticName = "SV_POSITION", .ComponentCount = 4 };
    const D3D11_QUERY_DESC stats = { .Query = D3D11_QUERY_PIPELINE_STATISTICS };
    const D3D11_RASTERIZER_DESC rasterizer = {
        .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE };
    const D3D11_VIEWPORT viewport = { .Width = raster_width, .Height = raster_height, .MaxDepth = 1 };
    const float clear[] = { 0, 0, 1, 1 };
    const UINT stride = 4 * sizeof(float), offset = 0;
    ID3D11GeometryShader *geometry = NULL;
    ID3D11RasterizerState *state = NULL;
    ID3D11Query *query = NULL;
    HRESULT hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(device,
        ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code),
        &declaration, 1, &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, NULL, &geometry);
    if (FAILED(hr)) goto done;
    hr = ID3D11Device_CreateRasterizerState(device, &rasterizer, &state);
    if (FAILED(hr)) goto done;
    if (statistics) {
        hr = ID3D11Device_CreateQuery(device, &stats, &query);
        if (FAILED(hr)) goto done;
    }

    ID3D11DeviceContext_GSSetShader(context, geometry, NULL, 0);
    ID3D11DeviceContext_SOSetTargets(context, 1, &stream, &offset);
    ID3D11DeviceContext_Draw(context, vertex_count, 0);
    ID3D11DeviceContext_SOSetTargets(context, 0, NULL, NULL);
    ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);

    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &stream, &stride, &offset);
    ID3D11DeviceContext_RSSetState(context, state);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_PSSetShader(context, target->shader, NULL, 0);
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &target->view, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(context, target->view, clear);
    if (query) ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_DrawAuto(context);
    if (query) ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);

    hr = check_raster_target(context, target, 1);
    if (hr != S_OK || !query) goto done;
    D3D11_QUERY_DATA_PIPELINE_STATISTICS result = { 0 };
    hr = wait_for_query(context, query, &result, sizeof(result), 0);
    const int match = hr == S_OK &&
        result.IAVertices == 3 && result.IAPrimitives == 1 &&
        result.VSInvocations == 3 && !result.GSInvocations && !result.GSPrimitives &&
        result.CInvocations == 1 && result.CPrimitives >= 1 &&
        result.PSInvocations >= raster_width * raster_height &&
        !result.HSInvocations && !result.DSInvocations && !result.CSInvocations;
    printf("WINETONG_D3D11_DRAW_AUTO_QUERY bytes=%u hr=%08lx ia=%llu primitives=%llu"
           " vs=%llu clip=%llu,%llu ps=%llu match=%d\n",
           (unsigned)sizeof(result), (unsigned long)hr, (unsigned long long)result.IAVertices,
           (unsigned long long)result.IAPrimitives, (unsigned long long)result.VSInvocations,
           (unsigned long long)result.CInvocations, (unsigned long long)result.CPrimitives,
           (unsigned long long)result.PSInvocations, match);
    if (!match && hr == S_OK) hr = E_FAIL;
done:
    if (query) ID3D11Query_Release(query);
    if (state) ID3D11RasterizerState_Release(state);
    if (geometry) ID3D11GeometryShader_Release(geometry);
    printf("WINETONG_D3D11_DRAW_AUTO bits=%u statistics=%d hr=%08lx\n",
           (unsigned)(sizeof(void *) * 8), statistics, (unsigned long)hr);
    return hr;
}

enum {
    indirect_first = 4,
    indirect_append = 24,
    indirect_all = 44,
    indirect_empty = 64,
    indirect_indexed = 84,
    indirect_first_late = 104,
    indirect_bytes = 120,
};

static HRESULT prepare_multistream_indirect(ID3D11Device *device, ID3D11DeviceContext *context,
                                            ID3D11Buffer **arguments, ID3D11Buffer **indices)
{
    static const char shader[] =
        "RWByteAddressBuffer args : register(u0);"
        "[numthreads(1,1,1)] void main() {"
        " args.Store4(4, uint4(1,1,0,0));"
        " args.Store4(24, uint4(2,1,1,0));"
        " args.Store4(44, uint4(3,1,0,0));"
        " args.Store4(64, uint4(0,1,0,0));"
        " args.Store4(84, uint4(3,1,1,0xffffffff));"
        " args.Store(100, 0);"
        " args.Store4(104, uint4(1,1,0,0));"
        "}";
    const D3D11_BUFFER_DESC arg_desc = {
        .ByteWidth = indirect_bytes, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,
    };
    const D3D11_UNORDERED_ACCESS_VIEW_DESC view_desc = {
        .Format = DXGI_FORMAT_R32_TYPELESS, .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = { .NumElements = indirect_bytes / 4, .Flags = D3D11_BUFFER_UAV_FLAG_RAW },
    };
    const UINT16 index_data[] = { 0, 1, 2, 3 };
    const D3D11_BUFFER_DESC index_desc = {
        .ByteWidth = sizeof(index_data), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_INDEX_BUFFER,
    };
    const D3D11_SUBRESOURCE_DATA index_seed = { .pSysMem = index_data };
    ID3D11UnorderedAccessView *view = NULL;
    ID3D11ComputeShader *compute = NULL;
    ID3DBlob *code = NULL;
    HRESULT hr;

#define CHECK_ARGS(call) do { if (FAILED(hr = (call))) goto done; } while (0)
    CHECK_ARGS(ID3D11Device_CreateBuffer(device, &arg_desc, NULL, arguments));
    CHECK_ARGS(ID3D11Device_CreateBuffer(device, &index_desc, &index_seed, indices));
    CHECK_ARGS(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)*arguments, &view_desc, &view));
    CHECK_ARGS(compile_shader(shader, "cs_5_0", &code));
    CHECK_ARGS(ID3D11Device_CreateComputeShader(device, ID3D10Blob_GetBufferPointer(code),
                                                ID3D10Blob_GetBufferSize(code), NULL, &compute));
    ID3D11DeviceContext_CSSetShader(context, compute, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &view, NULL);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11UnorderedAccessView *unbound = NULL;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &unbound, NULL);
    ID3D11DeviceContext_CSSetShader(context, NULL, NULL, 0);
done:
    if (compute) ID3D11ComputeShader_Release(compute);
    if (code) ID3D10Blob_Release(code);
    if (view) ID3D11UnorderedAccessView_Release(view);
#undef CHECK_ARGS
    return hr;
}

static void draw_stream(ID3D11DeviceContext *context, ID3D11Buffer *arguments, UINT offset,
                        UINT count, UINT first)
{
    if (arguments)
        ID3D11DeviceContext_DrawInstancedIndirect(context, arguments, offset);
    else
        ID3D11DeviceContext_Draw(context, count, first);
}

enum capture_flags {
    capture_append = 1,
    capture_keep_stride = 2,
    capture_keep_targets = 4,
    capture_skip_statistics = 8,
    capture_first_only = 16,
    capture_second_only = 32,
    capture_reverse_offsets = 64,
    capture_flush_between = 128,
    capture_skip_empty = 256,
};

static HRESULT capture_multistream(ID3D11Device *device, ID3D11DeviceContext *context,
                                  const float vertices[vertex_count][4], ID3D11Buffer *input,
                                  ID3D11Buffer *padded_input, int limited, enum capture_flags flags,
                                  const struct raster_target *target, ID3D11Buffer *arguments,
                                  ID3D11Buffer *indices)
{
    enum { stream_count = 2, records = 4 };
    const D3D11_SO_DECLARATION_ENTRY declaration[] = {
        { .Stream = 0, .SemanticName = "OUT_VALUE", .ComponentCount = 4, .OutputSlot = 0 },
        { .Stream = 1, .SemanticName = "OUT_VALUE", .ComponentCount = 4, .OutputSlot = 1 },
    };
    const UINT starts[stream_count] = { 1, limited ? 2 : 1 };
    const UINT strides[stream_count] = { sizeof(vertices[0]), sizeof(vertices[0]) };
    const UINT offsets[stream_count] = { starts[0] * strides[0], starts[1] * strides[1] };
    const UINT resume[stream_count] = { (UINT)-1, (UINT)-1 };
    const UINT input_stride = sizeof(vertices[0]), input_offset = 0;
    const UINT padded_stride = 8 * sizeof(float), padded_offset = 2 * sizeof(float);
    const int append = (flags & capture_append) != 0;
    const int statistics = (flags & capture_skip_statistics) == 0;
    const UINT first_vertex = flags & capture_second_only ? 1 : 0;
    UINT expected_vertices = vertex_count;
    if (flags & capture_first_only)
        expected_vertices = 1;
    if (flags & capture_second_only)
        expected_vertices = vertex_count - 1;
    const float bias[] = { 13, 19, 23, 31 };
    float initial[records][4];
    for (UINT i = 0; i < records; ++i)
        for (UINT c = 0; c < 4; ++c)
            initial[i][c] = -999;
    const D3D11_SUBRESOURCE_DATA seed = { .pSysMem = initial };
    D3D11_BUFFER_DESC buffer = { .ByteWidth = sizeof(initial), .Usage = D3D11_USAGE_DEFAULT,
                                .BindFlags = D3D11_BIND_STREAM_OUTPUT };
    ID3D11GeometryShader *geometry = NULL;
    ID3D11Buffer *streams[stream_count] = { 0 }, *readback = NULL;
    ID3D11Query *queries[stream_count] = { 0 };
    ID3D11Query *completion = NULL;
    UINT query_stream = stream_count;
    int completion_issued = 0;
    const char *step;
    HRESULT hr;
    int all_match = 1;

#define CHECK_MULTI(label, call) do { step = label; if (FAILED(hr = (call))) goto done; } while (0)
    const void *gs = target ? d3d11_multistream_raster_shader : d3d11_multistream_shader;
    const SIZE_T gs_size = target ? sizeof(d3d11_multistream_raster_shader) : sizeof(d3d11_multistream_shader);
    CHECK_MULTI("geometry", ID3D11Device_CreateGeometryShaderWithStreamOutput(device,
        gs, gs_size, declaration, stream_count, strides, stream_count,
        target ? 0 : D3D11_SO_NO_RASTERIZED_STREAM, NULL, &geometry));
    for (UINT stream = 0; stream < stream_count; ++stream) {
        const D3D11_QUERY_DESC query = {
            .Query = stream ? D3D11_QUERY_SO_STATISTICS_STREAM1 : D3D11_QUERY_SO_STATISTICS_STREAM0,
        };
        CHECK_MULTI("output-buffer", ID3D11Device_CreateBuffer(device, &buffer, &seed, &streams[stream]));
        if (statistics)
            CHECK_MULTI("query", ID3D11Device_CreateQuery(device, &query, &queries[stream]));
    }
    buffer.BindFlags = 0;
    buffer.Usage = D3D11_USAGE_STAGING;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK_MULTI("readback-buffer", ID3D11Device_CreateBuffer(device, &buffer, NULL, &readback));
    if (!statistics || (arguments && getenv("WINETONG_XFB_COMPLETION_EVENT"))) {
        const D3D11_QUERY_DESC event = { .Query = D3D11_QUERY_EVENT };
        CHECK_MULTI("completion-event", ID3D11Device_CreateQuery(device, &event, &completion));
    }

    if (target) {
        const float clear[] = { 0, 0, 1, 1 };
        const D3D11_VIEWPORT viewport = { .Width = raster_width, .Height = raster_height, .MaxDepth = 1 };
        ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        ID3D11DeviceContext_PSSetShader(context, target->shader, NULL, 0);
        ID3D11DeviceContext_OMSetRenderTargets(context, 1, &target->view, NULL);
        ID3D11DeviceContext_ClearRenderTargetView(context, target->view, clear);
    }
    ID3D11DeviceContext_GSSetShader(context, geometry, NULL, 0);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &input, &input_stride, &input_offset);
    ID3D11DeviceContext_SOSetTargets(context, stream_count, streams, offsets);
    if (statistics) {
        for (UINT stream = 0; stream < stream_count; ++stream)
            ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)queries[stream]);
    }
    if (arguments && !(flags & capture_skip_empty))
        ID3D11DeviceContext_DrawInstancedIndirect(context, arguments, indirect_empty);
    if (append) {
        const UINT first_args = flags & capture_reverse_offsets ? indirect_first_late : indirect_first;
        draw_stream(context, arguments, first_args, 1, 0);
        if (flags & capture_flush_between)
            ID3D11DeviceContext_Flush(context);
        if (!(flags & capture_keep_targets)) {
            ID3D11DeviceContext_SOSetTargets(context, 0, NULL, NULL);
            ID3D11DeviceContext_SOSetTargets(context, stream_count, streams, resume);
        }
        if (!(flags & capture_keep_stride))
            ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &padded_input, &padded_stride, &padded_offset);
        draw_stream(context, arguments, indirect_append, vertex_count - 1, 1);
    } else if (indices) {
        ID3D11DeviceContext_IASetIndexBuffer(context, indices, DXGI_FORMAT_R16_UINT, 0);
        ID3D11DeviceContext_DrawIndexedInstancedIndirect(context, arguments, indirect_indexed);
    } else {
        UINT args_offset = indirect_all;
        if (flags & capture_first_only) args_offset = indirect_first;
        if (flags & capture_second_only) args_offset = indirect_append;
        draw_stream(context, arguments, args_offset, expected_vertices, first_vertex);
    }
    if (statistics) {
        for (UINT stream = 0; stream < stream_count; ++stream)
            ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)queries[stream]);
    }
    ID3D11DeviceContext_SOSetTargets(context, 0, NULL, NULL);
    if (completion) {
        ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)completion);
        completion_issued = 1;
    }
    ID3D11DeviceContext_Flush(context);
    if (!statistics) {
        BOOL completed = FALSE;
        CHECK_MULTI("completion-wait", wait_for_query(context, completion, &completed, sizeof(completed),
                                                       D3D11_ASYNC_GETDATA_DONOTFLUSH));
        CHECK_MULTI("completion-value", completed ? S_OK : E_FAIL);
    }

    for (UINT stream = 0; stream < stream_count; ++stream) {
        D3D11_QUERY_DATA_SO_STATISTICS counts = { 0 };
        query_stream = stream;
        if (statistics)
            CHECK_MULTI("query-results", wait_for_query(context, queries[stream], &counts, sizeof(counts), 0));
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)readback, (ID3D11Resource *)streams[stream]);
        D3D11_MAPPED_SUBRESOURCE mapped;
        CHECK_MULTI("map", ID3D11DeviceContext_Map(context, (ID3D11Resource *)readback, 0,
                                                    D3D11_MAP_READ, 0, &mapped));
        const UINT capacity = records - starts[stream];
        const UINT written = capacity < expected_vertices ? capacity : expected_vertices;
        float expected[records][4];
        memcpy(expected, initial, sizeof(expected));
        for (UINT i = 0; i < written; ++i)
            for (UINT c = 0; c < 4; ++c)
                expected[starts[stream] + i][c] = vertices[first_vertex + i][c] + (stream ? bias[c] : 0);
        const int match = memcmp(mapped.pData, expected, sizeof(expected)) == 0;
        if (!match) {
            for (UINT row = 0; row < records; ++row) {
                uint32_t got[4], want[4];
                memcpy(got, (const unsigned char *)mapped.pData + row * sizeof(got), sizeof(got));
                memcpy(want, expected[row], sizeof(want));
                if (!memcmp(got, want, sizeof(got)))
                    continue;
                printf("WINETONG_D3D11_MULTISTREAM_BYTES limited=%d append=%d stream=%u record=%u "
                       "actual=%08x,%08x,%08x,%08x expected=%08x,%08x,%08x,%08x\n",
                       limited, append, stream, row, got[0], got[1], got[2], got[3],
                       want[0], want[1], want[2], want[3]);
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)readback, 0);
        if (statistics) {
            printf("WINETONG_D3D11_MULTISTREAM_STREAM limited=%d append=%d stream=%u written=%llu needed=%llu match=%d\n",
                   limited, append, stream, (unsigned long long)counts.NumPrimitivesWritten,
                   (unsigned long long)counts.PrimitivesStorageNeeded, match);
            all_match &= counts.NumPrimitivesWritten == written && counts.PrimitivesStorageNeeded == expected_vertices;
        } else {
            printf("WINETONG_D3D11_MULTISTREAM_READBACK stream=%u match=%d\n", stream, match);
        }
        all_match &= match;
    }
    if (target)
        CHECK_MULTI("raster", check_raster_target(context, target, 0));
    step = "compare";
    hr = all_match ? S_OK : E_FAIL;
done:
    if (completion_issued) {
        BOOL completed = FALSE;
        const HRESULT status = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)completion,
            &completed, sizeof(completed), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        const HRESULT device_status = ID3D11Device_GetDeviceRemovedReason(device);
        printf("WINETONG_D3D11_MULTISTREAM_EVENT limited=%d append=%d stream=%u completed=%d hr=%08lx device=%08lx\n",
               limited, append, query_stream, completed, (unsigned long)status, (unsigned long)device_status);
    }
    printf("WINETONG_D3D11_MULTISTREAM_CASE draw=%s limited=%d append=%d step=%s hr=%08lx\n",
           indices ? "indexed-indirect" : arguments ? "indirect" : "direct",
           limited, append, step, (unsigned long)hr);
    ID3D11DeviceContext_SOSetTargets(context, 0, NULL, NULL);
    ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);
    for (UINT stream = 0; stream < stream_count; ++stream) {
        if (queries[stream]) ID3D11Query_Release(queries[stream]);
        if (streams[stream]) ID3D11Buffer_Release(streams[stream]);
    }
    if (readback) ID3D11Buffer_Release(readback);
    if (completion) ID3D11Query_Release(completion);
    if (geometry) ID3D11GeometryShader_Release(geometry);
#undef CHECK_MULTI
    return hr;
}

int main(int argc, char **argv)
{
    static const char vertex_source[] =
        "void main(float4 p : POSITION, out float4 pos : SV_POSITION, out float4 attr : ATTRIB) "
        "{ pos = p; attr = p; }";
    static const char raster_vertex_source[] =
        "void main(float4 p : POSITION, out float4 attr : ATTRIB, out float4 pos : SV_POSITION) "
        "{ attr = p; pos = p; }";
    static const char alternate_vertex_source[] =
        "void main(float4 p : POSITION, out float4 extra : EXTRA, out float4 attr : ATTRIB, "
        "out float4 pos : SV_POSITION) { extra = p * 0.5; attr = p + float4(1, 0, 0, 0); pos = p; }";
    static const float vertices[][4] = {
        { 1.0f, 2.0f, 3.0f, 4.0f }, { -2.0f, 0.5f, 7.0f, 1.0f }, { 3.0f, 5.0f, -1.0f, 0.0f },
    };
    static const float fill_vertices[][4] = {
        { -1.0f, -1.0f, 0.0f, 1.0f }, { 3.0f, -1.0f, 0.0f, 1.0f }, { -1.0f, 3.0f, 0.0f, 1.0f },
    };
    const int auto_statistics = argc == 2 && !strcmp(argv[1], "11-draw-auto-statistics");
    const int auto_draw = auto_statistics || (argc == 2 && !strcmp(argv[1], "11-draw-auto"));
    const D3D11_SUBRESOURCE_DATA initial = { .pSysMem = auto_draw ? fill_vertices : vertices };
    const D3D11_INPUT_ELEMENT_DESC element = { .SemanticName = "POSITION",
        .Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA };
    D3D11_BUFFER_DESC buffer = { .ByteWidth = sizeof(vertices), .Usage = D3D11_USAGE_DEFAULT };
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D11Buffer *input = NULL, *padded_input = NULL, *stream = NULL, *readback = NULL;
    ID3D11Buffer *indirect_args = NULL, *indirect_indices = NULL;
    ID3D11InputLayout *layout = NULL;
    ID3D11VertexShader *vertex = NULL, *alternate = NULL;
    ID3DBlob *vs = NULL, *alternate_code = NULL;
    struct raster_target target = { 0 };
    D3D_FEATURE_LEVEL actual = 0;
    const int raster = argc == 2 && !strcmp(argv[1], "11-multistream-raster");
    const int indirect = argc == 2 && !strcmp(argv[1], "11-multistream-indirect");
    const int multistream = raster || indirect || (argc == 2 && !strcmp(argv[1], "11-multistream"));
    const D3D_FEATURE_LEVEL level = auto_draw || multistream || (argc == 2 && !strcmp(argv[1], "11")) ?
        D3D_FEATURE_LEVEL_11_0 : D3D_FEATURE_LEVEL_10_1;
    UINT stride = sizeof(vertices[0]), offset = 0;
    HRESULT hr;
    const char *step;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 2 && !strcmp(argv[1], "10")) return probe_d3d10(D3D10_FEATURE_LEVEL_10_1, 0);
    if (argc == 2 && !strcmp(argv[1], "10.0")) return probe_d3d10(D3D10_FEATURE_LEVEL_10_0, 0);
    if (argc == 2 && !strcmp(argv[1], "10.1-statistics")) return probe_d3d10(D3D10_FEATURE_LEVEL_10_1, 1);
    if (argc == 2 && !strcmp(argv[1], "10.0-statistics")) return probe_d3d10(D3D10_FEATURE_LEVEL_10_0, 1);

#define CHECK(label, call) do { step = label; if (FAILED(hr = (call))) goto done; } while (0)
    CHECK("device", D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1,
                D3D11_SDK_VERSION, &device, &actual, &context));
    CHECK("vertex-compile", compile_shader(raster ? raster_vertex_source : vertex_source, "vs_4_0", &vs));
    CHECK("vertex-shader", ID3D11Device_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(vs),
                ID3D10Blob_GetBufferSize(vs), NULL, &vertex));
    CHECK("layout", ID3D11Device_CreateInputLayout(device, &element, 1, ID3D10Blob_GetBufferPointer(vs),
                ID3D10Blob_GetBufferSize(vs), &layout));
    buffer.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    CHECK("input-buffer", ID3D11Device_CreateBuffer(device, &buffer, &initial, &input));
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &input, &stride, &offset);
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    if (auto_draw) {
        buffer.BindFlags = D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER;
        CHECK("stream-buffer", ID3D11Device_CreateBuffer(device, &buffer, NULL, &stream));
        CHECK("raster-target", create_raster_target(device, &target));
        ID3D11DeviceContext_VSSetShader(context, vertex, NULL, 0);
        step = "draw-auto";
        hr = draw_auto(device, context, vs, stream, &target, auto_statistics);
        goto done;
    }
    if (multistream) {
        float padded[vertex_count][8] = { 0 };
        for (unsigned int i = 0; i < vertex_count; ++i)
            memcpy(padded[i] + 2, vertices[i], sizeof(vertices[i]));
        const D3D11_SUBRESOURCE_DATA padded_data = { .pSysMem = padded };
        buffer.ByteWidth = sizeof(padded);
        CHECK("padded-input", ID3D11Device_CreateBuffer(device, &buffer, &padded_data, &padded_input));
        ID3D11DeviceContext_VSSetShader(context, vertex, NULL, 0);
        if (raster)
            CHECK("raster-target", create_raster_target(device, &target));
        if (indirect)
            CHECK("indirect-arguments", prepare_multistream_indirect(device, context, &indirect_args, &indirect_indices));
        step = "complete";
        const struct raster_target *draw_target = raster ? &target : NULL;
        const char *isolated = indirect ? getenv("WINETONG_XFB_ISOLATED_CASE") : NULL;
        if (isolated) {
            const struct {
                const char *name;
                enum capture_flags flags;
                int indexed;
            } cases[] = {
                { "indexed", 0, 1 },
                { "append", capture_append, 0 },
                { "append-no-statistics", capture_append | capture_skip_statistics, 0 },
                { "append-same-stride", capture_append | capture_keep_stride, 0 },
                { "two-draws", capture_append | capture_keep_targets, 0 },
                { "two-draws-same-stride", capture_append | capture_keep_targets | capture_keep_stride, 0 },
                { "first-draw-only", capture_first_only, 0 },
                { "second-draw-only", capture_second_only, 0 },
                { "split-draws", capture_append | capture_keep_targets | capture_keep_stride | capture_reverse_offsets, 0 },
                { "split-submissions", capture_append | capture_keep_targets | capture_keep_stride |
                                       capture_reverse_offsets | capture_flush_between, 0 },
                { "split-no-statistics", capture_append | capture_keep_targets | capture_keep_stride |
                                         capture_reverse_offsets | capture_skip_statistics, 0 },
                { "split-without-empty", capture_append | capture_keep_targets | capture_keep_stride |
                                         capture_reverse_offsets | capture_skip_empty, 0 },
            };
            hr = E_INVALIDARG;
            for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
                if (!strcmp(isolated, cases[i].name)) {
                    hr = capture_multistream(device, context, vertices, input, padded_input, 0, cases[i].flags,
                                            NULL, indirect_args, cases[i].indexed ? indirect_indices : NULL);
                    break;
                }
            }
            printf("WINETONG_D3D11_MULTISTREAM_ISOLATED case=%s hr=%08lx\n", isolated, (unsigned long)hr);
            goto done;
        }
        const HRESULT single = capture_multistream(device, context, vertices, input, padded_input, 0, 0,
                                                    draw_target, indirect_args, NULL);
        HRESULT repeat = S_OK;
        if (indirect && getenv("WINETONG_XFB_COMPLETION_EVENT")) {
            repeat = capture_multistream(device, context, vertices, input, padded_input, 0, 0,
                                         draw_target, indirect_args, NULL);
            printf("WINETONG_D3D11_MULTISTREAM_REPEAT hr=%08lx\n", (unsigned long)repeat);
        }
        const HRESULT resume = capture_multistream(device, context, vertices, input, padded_input, 0, capture_append,
                                                    draw_target, indirect_args, NULL);
        const HRESULT overflow = capture_multistream(device, context, vertices, input, padded_input, 1, capture_append,
                                                      draw_target, indirect_args, NULL);
        const HRESULT indexed = indirect ? capture_multistream(device, context, vertices, input, padded_input, 0, 0,
                                                                draw_target, indirect_args, indirect_indices) : S_OK;
        if (FAILED(single)) {
            step = "multistream-single";
            hr = single;
        } else if (FAILED(repeat)) {
            step = "multistream-repeat";
            hr = repeat;
        } else if (FAILED(resume)) {
            step = "multistream-resume";
            hr = resume;
        } else if (FAILED(overflow)) {
            step = "multistream-overflow";
            hr = overflow;
        } else if (FAILED(indexed)) {
            step = "multistream-indexed-indirect";
            hr = indexed;
        }
        goto done;
    }
    buffer.BindFlags = D3D11_BIND_STREAM_OUTPUT;
    CHECK("stream-buffer", ID3D11Device_CreateBuffer(device, &buffer, NULL, &stream));
    buffer.BindFlags = 0;
    buffer.Usage = D3D11_USAGE_STAGING;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK("readback-buffer", ID3D11Device_CreateBuffer(device, &buffer, NULL, &readback));

    CHECK("alternate-vertex-compile", compile_shader(alternate_vertex_source, "vs_4_0", &alternate_code));
    CHECK("alternate-vertex", ID3D11Device_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(alternate_code),
                    ID3D10Blob_GetBufferSize(alternate_code), NULL, &alternate));

    const struct {
        const char *label;
        ID3D11VertexShader *vertex;
        const void *code;
        SIZE_T size;
    } cases[] = {
        { "passthrough", vertex, ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs) },
        { "geometry", vertex, stream_geometry_shader, sizeof(stream_geometry_shader) },
        { "geometry-alternate-vertex", alternate, stream_geometry_shader, sizeof(stream_geometry_shader) },
    };
    step = "complete";
    hr = S_OK;
    for (unsigned int i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ID3D11DeviceContext_VSSetShader(context, cases[i].vertex, NULL, 0);
        const HRESULT capture = capture_stream(device, context, cases[i].code, cases[i].size,
                readback, stream, vertices, level < D3D_FEATURE_LEVEL_11_0, cases[i].label);
        printf("WINETONG_D3D11_STREAM_CASE case=%s hr=%08lx\n", cases[i].label, (unsigned long)capture);
        if (SUCCEEDED(hr) && FAILED(capture)) {
            hr = capture;
            step = cases[i].label;
        }
    }
#undef CHECK
done:
    if (multistream)
        printf("WINETONG_D3D11_MULTISTREAM_RESULT bits=%u actual=%04x step=%s hr=%08lx\n",
               (unsigned int)(sizeof(void *) * 8), (unsigned int)actual, step, (unsigned long)hr);
    printf("WINETONG_D3D11_STREAM_RESULT requested=%04x actual=%04x step=%s hr=%08lx\n",
           (unsigned int)level, (unsigned int)actual, step, (unsigned long)hr);
    if (context) ID3D11DeviceContext_ClearState(context);
    if (target.shader) ID3D11PixelShader_Release(target.shader);
    if (target.view) ID3D11RenderTargetView_Release(target.view);
    if (target.readback) ID3D11Texture2D_Release(target.readback);
    if (target.texture) ID3D11Texture2D_Release(target.texture);
    if (indirect_indices) ID3D11Buffer_Release(indirect_indices);
    if (indirect_args) ID3D11Buffer_Release(indirect_args);
    if (readback) ID3D11Buffer_Release(readback);
    if (stream) ID3D11Buffer_Release(stream);
    if (padded_input) ID3D11Buffer_Release(padded_input);
    if (input) ID3D11Buffer_Release(input);
    if (layout) ID3D11InputLayout_Release(layout);
    if (alternate) ID3D11VertexShader_Release(alternate);
    if (alternate_code) ID3D10Blob_Release(alternate_code);
    if (vertex) ID3D11VertexShader_Release(vertex);
    if (vs) ID3D10Blob_Release(vs);
    if (context) ID3D11DeviceContext_Release(context);
    if (device) ID3D11Device_Release(device);
    return FAILED(hr);
}
