/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d11-present-11-1.dxbc.h"

enum { WIDTH = 640, HEIGHT = 400, RUN_MS = 30000, WARMUP_MS = 5000, FRAME_MS = 33 };
enum { TIMING_BIN_US = 125, TIMING_BINS = 1601 };
enum { FIRST_INDEX = 1, VERTEX_OFFSET = -2 };

struct timings {
    unsigned bins[TIMING_BINS];
    unsigned samples;
};

static void sample_time(struct timings *timings, LONGLONG ticks, LONGLONG frequency)
{
    const uint64_t bin = (uint64_t)ticks * 1000000 / frequency / TIMING_BIN_US;
    timings->bins[bin < TIMING_BINS ? bin : TIMING_BINS - 1]++;
    timings->samples++;
}

static unsigned percentile(const struct timings *timings, unsigned percent)
{
    if (!timings->samples)
        return 0;
    const unsigned target = (timings->samples * percent + 99) / 100;
    unsigned count = 0;
    for (unsigned i = 0; i < TIMING_BINS; ++i) {
        count += timings->bins[i];
        if (count >= target)
            return i * TIMING_BIN_US;
    }
    return 0;
}

static void check(HRESULT hr, const char *step)
{
    if (FAILED(hr)) {
        fprintf(stderr, "WINETONG_D3D11_PRESENT_ERROR step=%s hr=%08lx\n", step, (unsigned long)hr);
        exit(1);
    }
}

static bool check_statistics(ID3D11DeviceContext *context, ID3D11Query *query, unsigned draws)
{
    D3D11_QUERY_DATA_PIPELINE_STATISTICS stats = { 0 };
    ID3D11Asynchronous *async = (ID3D11Asynchronous *)query;
    ID3D11DeviceContext_End(context, async);
    ID3D11DeviceContext_Flush(context);
    const ULONGLONG deadline = GetTickCount64() + 4000;
    HRESULT hr;
    while ((hr = ID3D11DeviceContext_GetData(context, async, &stats, sizeof(stats), 0)) == S_FALSE &&
           GetTickCount64() < deadline)
        Sleep(1);

    const UINT64 vertices = 3ull * draws;
    const bool match = hr == S_OK && stats.IAVertices == vertices && stats.IAPrimitives == draws &&
        stats.VSInvocations == vertices && stats.GSInvocations == 0 && stats.GSPrimitives == 0 &&
        stats.CInvocations == draws && stats.CPrimitives == draws && stats.PSInvocations > 0 &&
        stats.HSInvocations == 0 && stats.DSInvocations == 0 && stats.CSInvocations == 0;
    printf("WINETONG_D3D11_PRESENT_STATISTICS hr=%08lx draws=%u ia_vertices=%llu ia_primitives=%llu "
           "vs=%llu clip_input=%llu clip_output=%llu ps=%llu match=%u\n",
           (unsigned long)hr, draws, stats.IAVertices, stats.IAPrimitives, stats.VSInvocations,
           stats.CInvocations, stats.CPrimitives, stats.PSInvocations, match);
    return match;
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static HWND create_window(bool vertex_uav)
{
    const WNDCLASSW window_class = {
        .lpfnWndProc = window_proc, .hInstance = GetModuleHandleW(NULL),
        .lpszClassName = L"WineTongD3D11Present",
    };
    if (!RegisterClassW(&window_class))
        check(HRESULT_FROM_WIN32(GetLastError()), "register-window");
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rect = { 0, 0, WIDTH, HEIGHT };
    AdjustWindowRect(&rect, style, FALSE);
    const int width = rect.right - rect.left, height = rect.bottom - rect.top;
    const wchar_t *title = vertex_uav ? L"WineTong D3D11.1 - GPU vertex UAV" : L"WineTong D3D11 - 30s hardware presentation";
    HWND window = CreateWindowW(window_class.lpszClassName, title,
        style, (GetSystemMetrics(SM_CXSCREEN) - width) / 2, (GetSystemMetrics(SM_CYSCREEN) - height) / 2,
        width, height, NULL, NULL, window_class.hInstance, NULL);
    if (!window)
        check(HRESULT_FROM_WIN32(GetLastError()), "create-window");
    ShowWindow(window, SW_SHOW);
    return window;
}

static ID3DBlob *compile(const char *source, const char *profile)
{
    ID3DBlob *blob = NULL, *errors = NULL;
    HRESULT hr = D3DCompile(source, strlen(source), NULL, NULL, NULL, "main", profile, 0, 0, &blob, &errors);
    if (errors) {
        if (FAILED(hr))
            fputs(ID3D10Blob_GetBufferPointer(errors), stderr);
        ID3D10Blob_Release(errors);
    }
    check(hr, profile);
    return blob;
}

static ID3D11Buffer *create_counter(ID3D11Device *device, ID3D11RenderTargetView *rtv,
                                    ID3D11DeviceContext *context, ID3D11Buffer **staging,
                                    ID3D11UnorderedAccessView **view)
{
    const uint32_t zero = 0;
    const D3D11_SUBRESOURCE_DATA initial = { .pSysMem = &zero };
    D3D11_BUFFER_DESC desc = { .ByteWidth = sizeof(zero), .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS };
    ID3D11Buffer *counter;
    check(ID3D11Device_CreateBuffer(device, &desc, &initial, &counter), "uav-counter");
    const D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {
        .Format = DXGI_FORMAT_R32_TYPELESS, .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = { .NumElements = 1, .Flags = D3D11_BUFFER_UAV_FLAG_RAW },
    };
    check(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)counter, &uav, view), "uav-view");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = desc.MiscFlags = 0;
    check(ID3D11Device_CreateBuffer(device, &desc, NULL, staging), "uav-staging");
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, NULL, 1, 1, view, NULL);
    return counter;
}

enum { DRAW_ARGS_OFFSET = 16, INDEXED_ARGS_OFFSET = 40, ZERO_ARGS_OFFSET = 64, MARKERS_ARGS_OFFSET = 88,
       INDIRECT_BYTES = 112, STRIP_INDEX_COUNT = 10 };

static ID3D11Buffer *create_indirect_args(ID3D11Device *device, ID3D11UnorderedAccessView **view,
                                         ID3D11ComputeShader **shader, bool restart)
{
    static const char code[] =
        "RWByteAddressBuffer args : register(u0);"
        "[numthreads(1,1,1)] void main() {"
        "args.Store4(16, uint4(3, 1, 0, 3));"
        "args.Store4(40, uint4(3, 1, 1, 0xfffffffe));"
        "args.Store(56, 5);"
        "}";
    static const char strips[] =
        "RWByteAddressBuffer args : register(u0);"
        "[numthreads(1,1,1)] void main() {"
        "args.Store4(40, uint4(10, 1, 1, 0xfffffffe));"
        "args.Store(56, 5);"
        "args.Store4(64, uint4(0, 1, 1, 0xfffffffe));"
        "args.Store(80, 5);"
        "args.Store4(88, uint4(3, 1, 11, 0xfffffffe));"
        "args.Store(104, 5);"
        "}";
    ID3DBlob *compiled = compile(restart ? strips : code, "cs_5_0");
    check(ID3D11Device_CreateComputeShader(device, ID3D10Blob_GetBufferPointer(compiled),
        ID3D10Blob_GetBufferSize(compiled), NULL, shader), "indirect-args-shader");
    ID3D10Blob_Release(compiled);

    const D3D11_BUFFER_DESC buffer_desc = { .ByteWidth = INDIRECT_BYTES, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS };
    const D3D11_UNORDERED_ACCESS_VIEW_DESC view_desc = { .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = { .NumElements = INDIRECT_BYTES / sizeof(uint32_t), .Flags = D3D11_BUFFER_UAV_FLAG_RAW } };
    ID3D11Buffer *buffer;
    check(ID3D11Device_CreateBuffer(device, &buffer_desc, NULL, &buffer), "indirect-args-buffer");
    check(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)buffer, &view_desc, view),
          "indirect-args-view");
    return buffer;
}

int main(int argc, char **argv)
{
    bool vertex_uav = false, vertex_input = false, indexed = false, restart = false, indirect = false, paced = true;
    bool pipeline_statistics = false, warmup = false;
    unsigned sync_interval = 1;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--11-1"))
            vertex_uav = true;
        else if (!strcmp(argv[i], "--11-1-input"))
            vertex_uav = vertex_input = true;
        else if (!strcmp(argv[i], "--11-1-indexed"))
            vertex_uav = vertex_input = indexed = true;
        else if (!strcmp(argv[i], "--11-1-restart"))
            vertex_uav = vertex_input = indexed = restart = true;
        else if (!strcmp(argv[i], "--11-1-indirect"))
            vertex_uav = vertex_input = indexed = indirect = true;
        else if (!strcmp(argv[i], "--11-1-indirect-restart"))
            vertex_uav = vertex_input = indexed = indirect = restart = true;
        else if (!strcmp(argv[i], "--unpaced"))
            paced = false;
        else if (!strcmp(argv[i], "--no-vsync"))
            sync_interval = 0;
        else if (!strcmp(argv[i], "--pipeline-statistics"))
            pipeline_statistics = true;
        else if (!strcmp(argv[i], "--warmup"))
            warmup = true;
        else if (strcmp(argv[i], "11-present"))
            check(E_INVALIDARG, "option");
    }
    if ((pipeline_statistics || warmup) && vertex_uav)
        check(E_INVALIDARG, "benchmark-requires-d3d11.0");
    static const char vertex_source[] =
        "cbuffer Frame : register(b0) { float4 offset; };"
        "float4 main(float2 vertex : POSITION) : SV_Position { return float4(vertex + offset.xy, 0, 1); }";
    static const char pixel_source[] =
        "cbuffer Frame : register(b0) { float4 offset; float4 color; };"
        "float4 main() : SV_Target { return color; }";
    static const float vertices[][2] = { { -0.29f, -0.40f }, { 0, 0.44f }, { 0.29f, -0.40f } };
    static const float strip_vertices[][2] = {
        { -0.77f, -0.40f }, { -0.54f, 0.44f }, { -0.31f, -0.40f },
        { 0.27f, -0.40f }, { 0.50f, 0.44f }, { 0.73f, -0.40f },
    };
    static const uint16_t indices[] = { 0, -VERTEX_OFFSET, 1 - VERTEX_OFFSET, 2 - VERTEX_OFFSET };
    static const uint16_t strip_indices[] = {
        0, UINT16_MAX, -VERTEX_OFFSET, 1 - VERTEX_OFFSET, 2 - VERTEX_OFFSET,
        UINT16_MAX, UINT16_MAX, 3 - VERTEX_OFFSET, 4 - VERTEX_OFFSET, 5 - VERTEX_OFFSET, UINT16_MAX,
        UINT16_MAX, UINT16_MAX, UINT16_MAX,
    };
    const unsigned index_count = restart ? STRIP_INDEX_COUNT : sizeof(indices) / sizeof(uint16_t) - FIRST_INDEX;
    const unsigned uav_writes_per_frame = restart || indirect ? 6 : 3;
    static const float colors[][4] = { { 0.25f, 0.95f, 0.80f, 1 }, { 1, 0.62f, 0.20f, 1 } };
    const float background[] = { 0.05f, 0.105f, 0.21f, 1 };
    setvbuf(stdout, NULL, _IONBF, 0);
    HWND window = create_window(vertex_uav);
    const DXGI_SWAP_CHAIN_DESC swap_desc = {
        .BufferDesc = { .Width = WIDTH, .Height = HEIGHT, .Format = DXGI_FORMAT_R8G8B8A8_UNORM },
        .SampleDesc = { 1, 0 }, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
        .OutputWindow = window, .Windowed = TRUE, .SwapEffect = DXGI_SWAP_EFFECT_DISCARD,
    };
    const D3D_FEATURE_LEVEL requested = vertex_uav ? D3D_FEATURE_LEVEL_11_1 : D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL actual = 0;
    IDXGISwapChain *swap_chain;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    check(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &requested, 1,
        D3D11_SDK_VERSION, &swap_desc, &swap_chain, &device, &actual, &context), "device-swap-chain");
    if (actual != requested)
        return 1;

    ID3D11Texture2D *backbuffer;
    ID3D11RenderTargetView *rtv;
    check(IDXGISwapChain_GetBuffer(swap_chain, 0, &IID_ID3D11Texture2D, (void **)&backbuffer), "backbuffer");
    check(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)backbuffer, NULL, &rtv), "render-target");
    ID3D11Texture2D_Release(backbuffer);
    ID3D11Buffer *counter = NULL, *staging = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    if (vertex_uav)
        counter = create_counter(device, rtv, context, &staging, &uav);
    else
        ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);

    ID3D11UnorderedAccessView *indirect_view = NULL;
    ID3D11ComputeShader *indirect_shader = NULL;
    ID3D11Buffer *indirect_args =
        indirect ? create_indirect_args(device, &indirect_view, &indirect_shader, restart) : NULL;

    ID3DBlob *vs_code = vertex_uav ? NULL : compile(vertex_source, "vs_5_0");
    ID3DBlob *ps_code = compile(pixel_source, "ps_5_0");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11InputLayout *layout = NULL;
    const D3D11_INPUT_ELEMENT_DESC position =
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    const void *vertex_bytes = vertex_input ? fl11_1_present_input_vs :
        vertex_uav ? fl11_1_present_vs : ID3D10Blob_GetBufferPointer(vs_code);
    const SIZE_T vertex_size = vertex_input ? sizeof(fl11_1_present_input_vs) :
        vertex_uav ? sizeof(fl11_1_present_vs) : ID3D10Blob_GetBufferSize(vs_code);
    const bool has_input_layout = !vertex_uav || vertex_input;
    if (has_input_layout)
        check(ID3D11Device_CreateInputLayout(device, &position, 1, vertex_bytes, vertex_size, &layout), "input-layout");
    check(ID3D11Device_CreateVertexShader(device, vertex_bytes, vertex_size, NULL, &vs), "vertex-shader");
    check(ID3D11Device_CreatePixelShader(device, ID3D10Blob_GetBufferPointer(ps_code),
        ID3D10Blob_GetBufferSize(ps_code), NULL, &ps), "pixel-shader");
    if (vs_code)
        ID3D10Blob_Release(vs_code);
    ID3D10Blob_Release(ps_code);

    const D3D11_BUFFER_DESC vertices_desc =
        { .ByteWidth = restart ? sizeof(strip_vertices) : sizeof(vertices),
          .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_VERTEX_BUFFER };
    const D3D11_BUFFER_DESC frame_desc =
        { .ByteWidth = 8 * sizeof(float), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER };
    const D3D11_SUBRESOURCE_DATA data = { .pSysMem = restart ? strip_vertices : vertices };
    ID3D11Buffer *vbo = NULL, *frame_buffer;
    if (has_input_layout)
        check(ID3D11Device_CreateBuffer(device, &vertices_desc, &data, &vbo), "vertex-buffer");
    check(ID3D11Device_CreateBuffer(device, &frame_desc, NULL, &frame_buffer), "frame-buffer");
    const D3D11_RASTERIZER_DESC raster_desc =
        { .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE };
    ID3D11RasterizerState *raster;
    check(ID3D11Device_CreateRasterizerState(device, &raster_desc, &raster), "rasterizer");
    D3D11_VIEWPORT viewport = { .Width = vertex_uav ? 340 : WIDTH, .Height = HEIGHT, .MaxDepth = 1 };
    const UINT stride = sizeof(vertices[0]), offset = 0;
    ID3D11DeviceContext_IASetPrimitiveTopology(context, restart ?
        D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (has_input_layout) {
        ID3D11DeviceContext_IASetInputLayout(context, layout);
        ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vbo, &stride, &offset);
    }
    ID3D11Buffer *index_buffer = NULL;
    if (indexed) {
        const D3D11_BUFFER_DESC index_desc = {
            .ByteWidth = restart ? sizeof(strip_indices) : sizeof(indices),
            .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_INDEX_BUFFER };
        const D3D11_SUBRESOURCE_DATA index_data = { .pSysMem = restart ? strip_indices : indices };
        check(ID3D11Device_CreateBuffer(device, &index_desc, &index_data, &index_buffer), "index-buffer");
        ID3D11DeviceContext_IASetIndexBuffer(context, index_buffer, DXGI_FORMAT_R16_UINT, 0);
    }
    if (!vertex_uav)
        ID3D11DeviceContext_VSSetConstantBuffers(context, 0, 1, &frame_buffer);
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &frame_buffer);

    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency))
        check(E_FAIL, "performance-counter");
    struct timings draw_times = { 0 }, present_times = { 0 }, frame_times = { 0 };
    LONGLONG previous_frame = 0;
    ULONGLONG start = 0, elapsed = 0;
    unsigned frames = 0, draws = 0, next_report = 5;
    ID3D11Query *query = NULL;
    if (pipeline_statistics) {
        const D3D11_QUERY_DESC desc = { .Query = D3D11_QUERY_PIPELINE_STATISTICS };
        check(ID3D11Device_CreateQuery(device, &desc, &query), "create-pipeline-statistics");
    }
    const ULONGLONG measurement_start = GetTickCount64() + (warmup ? WARMUP_MS : 0);
    bool measuring = false;
    int closed = 0;
    do {
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                closed = 1;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (closed)
            break;
        const ULONGLONG frame_start = GetTickCount64();
        /* Warm up the same device and swap chain before starting the query and timers. */
        if (!measuring && frame_start >= measurement_start) {
            measuring = true;
            if (query)
                ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
        }
        elapsed = start ? frame_start - start : 0;
        const unsigned millis = elapsed % 4000;
        const float fraction = (millis < 2000 ? millis : 4000 - millis) / 2000.0f;
        float frame[8] = { 1.15f * fraction - 0.575f };
        if (indirect) {
            ID3D11UnorderedAccessView *none = NULL;
            ID3D11DeviceContext_CSSetShader(context, indirect_shader, NULL, 0);
            ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &indirect_view, NULL);
            ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
            ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &none, NULL);
            viewport.Width = restart ? 340 : WIDTH / 2 - 40;
            viewport.TopLeftX = restart ? (WIDTH - viewport.Width) * fraction : 10 + fraction * 30;
            ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        } else if (vertex_uav) {
            viewport.TopLeftX = (WIDTH - viewport.Width) * fraction;
            ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        }
        memcpy(frame + 4, colors[elapsed / 4000 % 2], sizeof(colors[0]));
        LARGE_INTEGER before_draw, before_present, after_present;
        QueryPerformanceCounter(&before_draw);
        ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)frame_buffer, 0, NULL, frame, 0, 0);
        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, background);
        if (indirect && restart) {
            ID3D11DeviceContext_DrawIndexedInstancedIndirect(context, indirect_args, INDEXED_ARGS_OFFSET);
            ID3D11DeviceContext_DrawIndexedInstancedIndirect(context, indirect_args, ZERO_ARGS_OFFSET);
            ID3D11DeviceContext_DrawIndexedInstancedIndirect(context, indirect_args, MARKERS_ARGS_OFFSET);
        } else if (indirect) {
            ID3D11DeviceContext_DrawInstancedIndirect(context, indirect_args, DRAW_ARGS_OFFSET);
            viewport.TopLeftX += WIDTH / 2;
            ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
            memcpy(frame + 4, colors[(elapsed / 4000 + 1) % 2], sizeof(colors[0]));
            ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)frame_buffer, 0, NULL, frame, 0, 0);
            ID3D11DeviceContext_DrawIndexedInstancedIndirect(context, indirect_args, INDEXED_ARGS_OFFSET);
        } else if (indexed)
            ID3D11DeviceContext_DrawIndexed(context, index_count, FIRST_INDEX, VERTEX_OFFSET);
        else
            ID3D11DeviceContext_Draw(context, 3, 0);
        if (measuring)
            draws++;
        QueryPerformanceCounter(&before_present);
        const HRESULT hr = IDXGISwapChain_Present(swap_chain, sync_interval, 0);
        QueryPerformanceCounter(&after_present);
        check(hr, "present");
        const ULONGLONG now = GetTickCount64();
        if (measuring && hr == S_OK) {
            if (!frames) {
                start = now;
                printf("WINETONG_D3D11_PRESENT_START actual=%04x duration_ms=%d paced=%u sync=%u "
                       "vertex_input=%u indexed=%u restart=%u indirect=%u statistics=%u\n",
                       (unsigned)actual, RUN_MS, paced, sync_interval, vertex_input, indexed, restart, indirect,
                       pipeline_statistics);
            } else {
                sample_time(&draw_times, before_present.QuadPart - before_draw.QuadPart, frequency.QuadPart);
                sample_time(&present_times, after_present.QuadPart - before_present.QuadPart, frequency.QuadPart);
                sample_time(&frame_times, after_present.QuadPart - previous_frame, frequency.QuadPart);
            }
            previous_frame = after_present.QuadPart;
            frames++;
        } else if (measuring && !start) {
            check(E_FAIL, "first-frame-not-presented");
        }
        if (elapsed >= (ULONGLONG)next_report * 1000) {
            printf("WINETONG_D3D11_PRESENT_TICK seconds=%u frames=%u\n", next_report, frames);
            next_report += 5;
        }
        if (paced && now - frame_start < FRAME_MS)
            Sleep(FRAME_MS - (DWORD)(now - frame_start));
    } while (elapsed < RUN_MS);

    bool success = elapsed >= RUN_MS && frames >= 120;
    if (query) {
        success = measuring && check_statistics(context, query, draws) && success;
        ID3D11Query_Release(query);
    }
    ID3D11DeviceContext_ClearState(context);
    if (vertex_uav) {
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)counter);
        D3D11_MAPPED_SUBRESOURCE readback;
        check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &readback), "map-uav-counter");
        const uint32_t count = *(const uint32_t *)readback.pData;
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        printf("WINETONG_D3D11_PRESENT_UAV counter=%u expected=%u\n", count, draws * uav_writes_per_frame);
        success = success && count == draws * uav_writes_per_frame;
        ID3D11UnorderedAccessView_Release(uav);
        ID3D11Buffer_Release(staging);
        ID3D11Buffer_Release(counter);
    }
    printf("WINETONG_D3D11_PRESENT_TIMINGS frame_p50_us=%u frame_p95_us=%u draw_p50_us=%u draw_p95_us=%u "
           "present_p50_us=%u present_p95_us=%u\n", percentile(&frame_times, 50), percentile(&frame_times, 95),
           percentile(&draw_times, 50), percentile(&draw_times, 95), percentile(&present_times, 50),
           percentile(&present_times, 95));
    printf("WINETONG_D3D11_PRESENT_RESULT status=%d frames=%u duration_ms=%llu paced=%u sync=%u\n",
           !success, frames, elapsed, paced, sync_interval);
    ID3D11RasterizerState_Release(raster);
    ID3D11Buffer_Release(frame_buffer);
    if (index_buffer)
        ID3D11Buffer_Release(index_buffer);
    if (indirect_args) {
        ID3D11Buffer_Release(indirect_args);
        ID3D11UnorderedAccessView_Release(indirect_view);
        ID3D11ComputeShader_Release(indirect_shader);
    }
    if (has_input_layout) {
        ID3D11Buffer_Release(vbo);
        ID3D11InputLayout_Release(layout);
    }
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11RenderTargetView_Release(rtv);
    IDXGISwapChain_Release(swap_chain);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    DestroyWindow(window);
    return !success;
}
