/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#include <windows.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { width = 16, height = 8, target_count = 2, samples = 4, vertices_per_draw = 6, draw_count = 4 };
enum test_case { strict, without_depth, without_stencil, read_only, case_count };
enum color_source { clear, seed, result };

static const DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
static const uint8_t colors[][target_count][4] = {
    [clear]  = { {   0,   0,   0, 255 }, {   0,   0, 255, 255 } },
    [seed]   = { {   0, 255, 255, 255 }, { 255, 255,   0, 255 } },
    [result] = { { 255,   0,   0, 255 }, {   0, 255,   0, 255 } },
};
static const char *const case_names[] = { "strict", "without-depth", "without-stencil", "read-only" };

static const char shader_source[] =
    "float4 vertex(float3 position : POSITION) : SV_Position { return float4(position, 1); }\n"
    "struct Targets { float4 left : SV_Target0; float4 right : SV_Target1; };\n"
    "Targets seed() { Targets t; t.left = float4(0,1,1,1); t.right = float4(1,1,0,1); return t; }\n"
    "Targets result() { Targets t; t.left = float4(1,0,0,1); t.right = float4(0,1,0,1); return t; }\n";

struct device {
    ID3D11Device *d3d11;
    ID3D11DeviceContext *context;
    ID3D10Device1 *d3d10;
    HMODULE d3d10_module;
};

struct target {
    ID3D11Texture2D *multisample, *resolved, *staging;
    ID3D11RenderTargetView *view;
};

static void check(HRESULT hr, const char *step)
{
    if (FAILED(hr)) {
        printf("WINETONG_D3D_MSAA_ERROR step=%s hr=%08lx\n", step, (unsigned long)hr);
        exit(1);
    }
}

static ID3DBlob *compile(const char *entry, const char *profile)
{
    ID3DBlob *blob = NULL, *errors = NULL;
    HRESULT hr = D3DCompile(shader_source, sizeof(shader_source) - 1, NULL, NULL, NULL,
                            entry, profile, 0, 0, &blob, &errors);
    if (errors) {
        fprintf(stderr, "%.*s\n", (int)ID3D10Blob_GetBufferSize(errors),
                (char *)ID3D10Blob_GetBufferPointer(errors));
        ID3D10Blob_Release(errors);
    }
    check(hr, "compile-shader");
    return blob;
}

static struct device create_device(bool d3d10)
{
    struct device dev = { 0 };
    if (d3d10) {
        typedef HRESULT (WINAPI *create_d3d10_device)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE,
            UINT, D3D10_FEATURE_LEVEL1, UINT, ID3D10Device1 **);
        dev.d3d10_module = LoadLibraryW(L"d3d10_1.dll");
        const create_d3d10_device create = dev.d3d10_module ?
            (create_d3d10_device)GetProcAddress(dev.d3d10_module, "D3D10CreateDevice1") : NULL;
        check(create ? S_OK : HRESULT_FROM_WIN32(GetLastError()), "load-d3d10.1");
        check(create(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0,
                     D3D10_FEATURE_LEVEL_10_1, D3D10_1_SDK_VERSION, &dev.d3d10),
              "create-d3d10.1");
        /* DXVK exposes both frontends on the same device and immediate context. */
        check(ID3D10Device1_QueryInterface(dev.d3d10, &IID_ID3D11Device, (void **)&dev.d3d11),
              "get-d3d11-resource-interface");
        ID3D11Device_GetImmediateContext(dev.d3d11, &dev.context);
    } else {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1,
                                D3D11_SDK_VERSION, &dev.d3d11, NULL, &dev.context), "create-d3d11.0");
    }

    const D3D_FEATURE_LEVEL actual = ID3D11Device_GetFeatureLevel(dev.d3d11);
    const D3D_FEATURE_LEVEL expected = d3d10 ? D3D_FEATURE_LEVEL_10_1 : D3D_FEATURE_LEVEL_11_0;
    printf("WINETONG_D3D_MSAA_DEVICE api=%s expected=%04x actual=%04x\n",
           d3d10 ? "10.1" : "11.0", expected, actual);
    if (actual != expected)
        exit(1);
    return dev;
}

static struct target create_target(ID3D11Device *device)
{
    struct target target;
    D3D11_TEXTURE2D_DESC desc = { .Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
        .Format = color_format, .SampleDesc = { samples, 0 }, .BindFlags = D3D11_BIND_RENDER_TARGET };
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &target.multisample), "msaa-color");
    check(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target.multisample,
                                              NULL, &target.view), "msaa-color-view");
    /* Both source and destination are renderable so DXVK can fold the resolve into rendering. */
    desc.SampleDesc.Count = 1;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &target.resolved), "resolve-color");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &target.staging), "readback-color");
    return target;
}

static ID3D11DepthStencilState *depth_stencil(ID3D11Device *device, bool depth, bool stencil,
    D3D11_DEPTH_WRITE_MASK depth_write, D3D11_COMPARISON_FUNC depth_func,
    D3D11_STENCIL_OP stencil_op, D3D11_COMPARISON_FUNC stencil_func)
{
    const D3D11_DEPTH_STENCILOP_DESC face = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
        stencil_op, stencil_func };
    const D3D11_DEPTH_STENCIL_DESC desc = { .DepthEnable = depth, .DepthWriteMask = depth_write,
        .DepthFunc = depth_func, .StencilEnable = stencil, .StencilReadMask = 0xff, .StencilWriteMask = 0xff,
        .FrontFace = face, .BackFace = face };
    ID3D11DepthStencilState *state;
    check(ID3D11Device_CreateDepthStencilState(device, &desc, &state), "depth-stencil-state");
    return state;
}

static ID3D11PixelShader *pixel_shader(ID3D11Device *device, const char *entry)
{
    ID3DBlob *code = compile(entry, "ps_4_0");
    ID3D11PixelShader *shader;
    check(ID3D11Device_CreatePixelShader(device, ID3D10Blob_GetBufferPointer(code),
                                         ID3D10Blob_GetBufferSize(code), NULL, &shader), "pixel-shader");
    ID3D10Blob_Release(code);
    return shader;
}

static void draw(const struct device *dev, UINT index)
{
    if (dev->d3d10)
        ID3D10Device1_Draw(dev->d3d10, vertices_per_draw, index * vertices_per_draw);
    else
        ID3D11DeviceContext_Draw(dev->context, vertices_per_draw, index * vertices_per_draw);
}

static void resolve(const struct device *dev, const struct target *target)
{
    if (dev->d3d10) {
        ID3D10Resource *src, *dst;
        check(ID3D11Texture2D_QueryInterface(target->multisample, &IID_ID3D10Resource, (void **)&src), "d3d10-msaa-resource");
        check(ID3D11Texture2D_QueryInterface(target->resolved, &IID_ID3D10Resource, (void **)&dst), "d3d10-resolve-resource");
        ID3D10Device1_ResolveSubresource(dev->d3d10, dst, 0, src, 0, color_format);
        ID3D10Resource_Release(dst);
        ID3D10Resource_Release(src);
    } else {
        ID3D11DeviceContext_ResolveSubresource(dev->context, (ID3D11Resource *)target->resolved, 0,
                                              (ID3D11Resource *)target->multisample, 0, color_format);
    }
}

static bool check_pixels(ID3D11DeviceContext *context, const struct target *target,
                         enum test_case test, unsigned attachment)
{
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)target->staging,
                                      (ID3D11Resource *)target->resolved);
    D3D11_MAPPED_SUBRESOURCE mapped;
    check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)target->staging, 0,
                                  D3D11_MAP_READ, 0, &mapped), "read-resolved-color");

    unsigned matched = 0;
    for (unsigned y = 0; y < height; ++y) {
        const uint8_t *row = (const uint8_t *)mapped.pData + y * mapped.RowPitch;
        for (unsigned x = 0; x < width; ++x) {
            const unsigned band = x / (width / 4);
            const bool depth_passes = test == without_depth || band >= 2;
            const bool stencil_passes = test == without_stencil || band % 2 == 0;
            enum color_source source = band < 2 ? seed : clear;
            if (depth_passes && stencil_passes)
                source = result;
            const uint8_t *actual = row + 4 * x;
            const uint8_t *expected = colors[source][attachment];
            if (!memcmp(actual, expected, 4)) {
                ++matched;
            } else if (matched == y * width + x) {
                printf("WINETONG_D3D_MSAA_PIXEL_ERROR case=%s target=%u x=%u y=%u actual=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                       case_names[test], attachment, x, y, actual[0], actual[1], actual[2], actual[3],
                       expected[0], expected[1], expected[2], expected[3]);
            }
        }
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)target->staging, 0);
    printf("WINETONG_D3D_MSAA_PIXELS case=%s target=%u matched=%u total=%u\n",
           case_names[test], attachment, matched, width * height);
    return matched == width * height;
}

static bool check_statistics(const struct device *dev, ID3D11Query *query11, ID3D10Query *query10,
                             enum test_case test)
{
    D3D11_QUERY_DATA_PIPELINE_STATISTICS data;
    memset(&data, 0xff, sizeof(data));
    const UINT size = query10 ? ID3D10Query_GetDataSize(query10) : ID3D11Query_GetDataSize(query11);
    HRESULT hr = E_INVALIDARG;
    ID3D11DeviceContext_Flush(dev->context);
    const ULONGLONG start = GetTickCount64();
    while (size == sizeof(data)) {
        hr = query10 ? ID3D10Query_GetData(query10, &data, sizeof(data), 0) :
            ID3D11DeviceContext_GetData(dev->context, (ID3D11Asynchronous *)query11, &data, sizeof(data), 0);
        if (hr != S_FALSE || GetTickCount64() - start >= 5000)
            break;
        Sleep(1);
    }
    const unsigned vertices = draw_count * vertices_per_draw, primitives = vertices / 3;
    const bool match = hr == S_OK && data.IAVertices == vertices && data.IAPrimitives == primitives &&
        data.VSInvocations == vertices && data.GSInvocations == 0 && data.GSPrimitives == 0 &&
        data.CInvocations == primitives && data.CPrimitives == primitives &&
        data.PSInvocations > 0 && data.PSInvocations != UINT64_MAX &&
        data.HSInvocations == 0 && data.DSInvocations == 0 && data.CSInvocations == 0;
    printf("WINETONG_D3D_MSAA_QUERY case=%s size=%u hr=%08lx ia=%" PRIu64 "/%" PRIu64
           " vs=%" PRIu64 " gs=%" PRIu64 "/%" PRIu64 " clip=%" PRIu64 "/%" PRIu64
           " ps=%" PRIu64 " hs=%" PRIu64 " ds=%" PRIu64 " cs=%" PRIu64 " match=%d\n",
           case_names[test], size, (unsigned long)hr, (uint64_t)data.IAVertices, (uint64_t)data.IAPrimitives,
           (uint64_t)data.VSInvocations, (uint64_t)data.GSInvocations, (uint64_t)data.GSPrimitives,
           (uint64_t)data.CInvocations, (uint64_t)data.CPrimitives, (uint64_t)data.PSInvocations,
           (uint64_t)data.HSInvocations, (uint64_t)data.DSInvocations, (uint64_t)data.CSInvocations, match);
    return match;
}

int main(int argc, char **argv)
{
    const bool pixels_only = argc == 3 && !strcmp(argv[2], "--pixels-only");
    if (argc != 2 && !pixels_only)
        return 2;
    const bool d3d10 = !strcmp(argv[1], "10.1-msaa-statistics");
    if (!d3d10 && strcmp(argv[1], "11-msaa-statistics"))
        return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    const struct device dev = create_device(d3d10);
    ID3D11Device *device = dev.d3d11;
    ID3D11DeviceContext *context = dev.context;

    struct target targets[target_count];
    ID3D11RenderTargetView *views[target_count];
    for (unsigned i = 0; i < target_count; ++i) {
        targets[i] = create_target(device);
        views[i] = targets[i].view;
    }
    const D3D11_TEXTURE2D_DESC depth_desc = { .Width = width, .Height = height, .MipLevels = 1,
        .ArraySize = 1, .Format = DXGI_FORMAT_D24_UNORM_S8_UINT, .SampleDesc = { samples, 0 },
        .BindFlags = D3D11_BIND_DEPTH_STENCIL };
    ID3D11Texture2D *depth;
    ID3D11DepthStencilView *dsv, *read_only_dsv = NULL;
    check(ID3D11Device_CreateTexture2D(device, &depth_desc, NULL, &depth), "msaa-depth-stencil");
    check(ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth, NULL, &dsv), "depth-stencil-view");
    if (!d3d10) {
        const D3D11_DEPTH_STENCIL_VIEW_DESC desc = { .Format = depth_desc.Format,
            .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS,
            .Flags = D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL };
        check(ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth, &desc, &read_only_dsv),
              "read-only-depth-stencil-view");
    }

    /* Four strips cover both depth and stencil outcomes independently. */
#define QUAD(left, right, z) { left, -1, z }, { right, -1, z }, { left, 1, z }, \
                            { left, 1, z }, { right, -1, z }, { right, 1, z }
    const float vertices[][3] = { QUAD(-1, 0, .25f), QUAD(-.5f, 0, .5f), QUAD(.5f, 1, .5f), QUAD(-1, 1, .5f) };
#undef QUAD
    const D3D11_BUFFER_DESC input_desc = { .ByteWidth = sizeof(vertices), .Usage = D3D11_USAGE_IMMUTABLE,
        .BindFlags = D3D11_BIND_VERTEX_BUFFER };
    const D3D11_SUBRESOURCE_DATA vertex_data = { .pSysMem = vertices };
    ID3D11Buffer *input;
    check(ID3D11Device_CreateBuffer(device, &input_desc, &vertex_data, &input), "vertex-buffer");
    ID3DBlob *code = compile("vertex", "vs_4_0");
    const D3D11_INPUT_ELEMENT_DESC element = { .SemanticName = "POSITION", .Format = DXGI_FORMAT_R32G32B32_FLOAT };
    ID3D11InputLayout *layout;
    ID3D11VertexShader *vs;
    check(ID3D11Device_CreateInputLayout(device, &element, 1, ID3D10Blob_GetBufferPointer(code),
                                         ID3D10Blob_GetBufferSize(code), &layout), "input-layout");
    check(ID3D11Device_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(code),
                                          ID3D10Blob_GetBufferSize(code), NULL, &vs), "vertex-shader");
    ID3D10Blob_Release(code);
    ID3D11PixelShader *ps_seed = pixel_shader(device, "seed"), *ps_result = pixel_shader(device, "result");

    const D3D11_RASTERIZER_DESC raster_desc = { .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
        .DepthClipEnable = TRUE, .MultisampleEnable = TRUE };
    ID3D11RasterizerState *raster;
    check(ID3D11Device_CreateRasterizerState(device, &raster_desc, &raster), "multisample-rasterizer");
    const D3D11_BLEND_DESC blend_desc = { .RenderTarget = { { .SrcBlend = D3D11_BLEND_ONE,
        .DestBlend = D3D11_BLEND_ZERO, .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE,
        .DestBlendAlpha = D3D11_BLEND_ZERO, .BlendOpAlpha = D3D11_BLEND_OP_ADD } } };
    ID3D11BlendState *no_color_write;
    check(ID3D11Device_CreateBlendState(device, &blend_desc, &no_color_write), "preserve-msaa-color");
    ID3D11DepthStencilState *write_depth = depth_stencil(device, true, false, D3D11_DEPTH_WRITE_MASK_ALL,
        D3D11_COMPARISON_ALWAYS, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS);
    ID3D11DepthStencilState *write_stencil = depth_stencil(device, false, true, D3D11_DEPTH_WRITE_MASK_ZERO,
        D3D11_COMPARISON_ALWAYS, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS);

    const D3D11_VIEWPORT viewport = { .Width = width, .Height = height, .MaxDepth = 1.0f };
    const UINT stride = sizeof(vertices[0]), offset = 0;
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &input, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);

    const enum test_case cases = d3d10 ? read_only : case_count;
    unsigned passed = 0;
    for (enum test_case test = strict; test < cases; ++test) {
        ID3D11DepthStencilState *test_state = depth_stencil(device, test != without_depth,
            test != without_stencil, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_LESS,
            D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL);
        ID3D11DeviceContext_OMSetRenderTargets(context, target_count, views, dsv);
        for (unsigned i = 0; i < target_count; ++i) {
            float background[4];
            for (unsigned c = 0; c < 4; ++c)
                background[c] = colors[clear][i][c] / 255.0f;
            ID3D11DeviceContext_ClearRenderTargetView(context, views[i], background);
        }
        ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, .75f, 1);

        ID3D11Query *query11 = NULL;
        ID3D10Query *query10 = NULL;
        if (!pixels_only && d3d10) {
            const D3D10_QUERY_DESC desc = { .Query = D3D10_QUERY_PIPELINE_STATISTICS };
            check(ID3D10Device1_CreateQuery(dev.d3d10, &desc, &query10), "d3d10-pipeline-statistics");
            ID3D10Query_Begin(query10);
        } else if (!pixels_only) {
            const D3D11_QUERY_DESC desc = { .Query = D3D11_QUERY_PIPELINE_STATISTICS };
            check(ID3D11Device_CreateQuery(device, &desc, &query11), "d3d11-pipeline-statistics");
            ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query11);
        }

        ID3D11DeviceContext_PSSetShader(context, ps_seed, NULL, 0);
        ID3D11DeviceContext_OMSetBlendState(context, NULL, NULL, ~0U);
        ID3D11DeviceContext_OMSetDepthStencilState(context, write_depth, 0);
        draw(&dev, 0);
        ID3D11DeviceContext_OMSetBlendState(context, no_color_write, NULL, ~0U);
        ID3D11DeviceContext_OMSetDepthStencilState(context, write_stencil, 2);
        draw(&dev, 1);
        draw(&dev, 2);
        if (test == read_only)
            ID3D11DeviceContext_OMSetRenderTargets(context, target_count, views, read_only_dsv);
        ID3D11DeviceContext_PSSetShader(context, ps_result, NULL, 0);
        ID3D11DeviceContext_OMSetBlendState(context, NULL, NULL, ~0U);
        ID3D11DeviceContext_OMSetDepthStencilState(context, test_state, 1);
        draw(&dev, 3);

        if (query10)
            ID3D10Query_End(query10);
        else if (query11)
            ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query11);
        for (unsigned i = 0; i < target_count; ++i)
            resolve(&dev, &targets[i]);
        ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);

        bool matched = pixels_only || check_statistics(&dev, query11, query10, test);
        for (unsigned i = 0; i < target_count; ++i)
            matched = check_pixels(context, &targets[i], test, i) && matched;
        passed += matched;
        if (query10)
            ID3D10Query_Release(query10);
        else if (query11)
            ID3D11Query_Release(query11);
        ID3D11DepthStencilState_Release(test_state);
    }

    ID3D11DeviceContext_ClearState(context);
    ID3D11DepthStencilState_Release(write_stencil);
    ID3D11DepthStencilState_Release(write_depth);
    ID3D11BlendState_Release(no_color_write);
    ID3D11RasterizerState_Release(raster);
    ID3D11PixelShader_Release(ps_result);
    ID3D11PixelShader_Release(ps_seed);
    ID3D11VertexShader_Release(vs);
    ID3D11InputLayout_Release(layout);
    ID3D11Buffer_Release(input);
    if (read_only_dsv)
        ID3D11DepthStencilView_Release(read_only_dsv);
    ID3D11DepthStencilView_Release(dsv);
    ID3D11Texture2D_Release(depth);
    for (unsigned i = 0; i < target_count; ++i) {
        ID3D11RenderTargetView_Release(targets[i].view);
        ID3D11Texture2D_Release(targets[i].multisample);
        ID3D11Texture2D_Release(targets[i].resolved);
        ID3D11Texture2D_Release(targets[i].staging);
    }
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    if (d3d10) {
        ID3D10Device1_Release(dev.d3d10);
        FreeLibrary(dev.d3d10_module);
    }

    const bool match = passed == cases;
    printf("WINETONG_D3D_MSAA_RESULT bits=%u api=%s samples=%u targets=%u depth_stencil=d24s8 cases=%u passed=%u match=%d statistics=%d\n",
           (unsigned)(sizeof(void *) * 8), d3d10 ? "10.1" : "11.0", samples, target_count, cases, passed, match, !pixels_only);
    return !match;
}
