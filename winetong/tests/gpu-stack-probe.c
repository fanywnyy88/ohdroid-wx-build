/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * WineTong graphics-stack probe.
 *
 * Runs a sequence of D3D11 workloads in one process and writes raw
 * per-phase samples as JSON lines next to the executable. The probe does
 * not decide pass or fail and does not know about WineTong's thresholds;
 * winetong/tests/gpu-stack-report.py turns the JSONL into a table.
 *
 * Phases (all measured after a warm-up window):
 *   clear-vsync0 / clear-vsync1  clear + Present, queue depth and pacing
 *   draws-1/10/100/1000         N triangle draws + Present, per-draw cost
 *   upload                      1920x1080 texture upload + draw + Present
 *   compile-cold/-warm          64 unique pixel shaders, first use vs reuse
 *
 * Timing:
 *   frame_us    Present-to-Present interval
 *   draw_us     CPU time in Clear/Draw/UpdateSubresource
 *   present_us  CPU time in IDXGISwapChain::Present
 *   gpu_us      D3D11_QUERY_EVENT completion lag recorded after the frame's
 *               draws; a ring of queries keeps four frames in flight
 *   gpu_time_ms D3D11_QUERY_TIMESTAMP_DISJOINT/TIMESTAMP for the measured
 *               phase, when the driver supports timestamp queries
 *
 * The probe uses SV_VertexID and a constant buffer, so it needs no vertex
 * buffer and no input layout. D3DCompile runs while creating the shaders for
 * the steady-state phases; the compile phase precompiles all 64 blobs before
 * its timed section so only DXVK's shader/pipeline creation is measured.
 *
 * Usage (Wine command line or double-click):
 *   gpu-stack-probe-x86_64.exe [--tag NAME] [--out FILE] [--seconds N]
 *       [--quick] [--only clear,draws,upload,compile]
 *       [--width N] [--height N] [--no-window]
 *
 * Output: <exe directory>\gpu-stack-<tag>-<arch>-<timestamp>.jsonl
 * The last line is {"event":"done","failures":N}.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <winver.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

enum {
    DEFAULT_WIDTH = 640,
    DEFAULT_HEIGHT = 400,
    DEFAULT_SECONDS = 5,
    QUICK_SECONDS = 3,
    DEFAULT_WARMUP_MS = 1000,
    EVENT_SLOTS = 8,
    COMPILE_SHADERS = 64,
    UPLOAD_WIDTH = 1920,
    UPLOAD_HEIGHT = 1080,
    MAX_PATH_LENGTH = 1024,
};

struct samples {
    uint64_t *values;
    size_t count;
    size_t capacity;
};

static void samples_init(struct samples *samples)
{
    samples->values = NULL;
    samples->count = 0;
    samples->capacity = 0;
}

static void samples_free(struct samples *samples)
{
    free(samples->values);
    samples_init(samples);
}

static bool samples_add(struct samples *samples, uint64_t value)
{
    if (samples->count == samples->capacity) {
        const size_t capacity = samples->capacity ? samples->capacity * 2 : 1024;
        uint64_t *values = realloc(samples->values, capacity * sizeof(*values));
        if (!values)
            return false;
        samples->values = values;
        samples->capacity = capacity;
    }
    samples->values[samples->count++] = value;
    return true;
}

static int compare_u64(const void *left, const void *right)
{
    const uint64_t a = *(const uint64_t *)left, b = *(const uint64_t *)right;
    return a < b ? -1 : a > b ? 1 : 0;
}

static uint64_t samples_percentile(const struct samples *samples, unsigned percent)
{
    if (!samples->count)
        return 0;
    const size_t index = (samples->count * percent + 99) / 100 - 1;
    return samples->values[index < samples->count ? index : samples->count - 1];
}

static uint64_t samples_max(const struct samples *samples)
{
    return samples->count ? samples->values[samples->count - 1] : 0;
}

static void samples_sort(struct samples *samples)
{
    if (samples->count > 1)
        qsort(samples->values, samples->count, sizeof(*samples->values), compare_u64);
}

struct probe {
    FILE *output;
    HWND window;
    bool quit;
    bool no_window;
    bool baseline;
    char tag[64];
    unsigned seconds;
    unsigned warmup_ms;
    unsigned width;
    unsigned height;
    unsigned compile_seed;
    bool run_clear, run_draws, run_upload, run_compile;
    unsigned failures;
    LONGLONG frequency;
};

struct phase {
    struct samples frame;
    struct samples draw;
    struct samples present;
    struct samples upload;
    struct samples gpu;
    unsigned frames;
    uint64_t duration_ms;
    double gpu_time_ms;
    bool has_gpu_time;
};

struct gpu_ring {
    ID3D11Query *queries[EVENT_SLOTS];
    LONGLONG submitted[EVENT_SLOTS];
    bool active[EVENT_SLOTS];
    unsigned next;
};

struct context {
    struct probe *probe;
    HWND window;
    ID3D11Device *device;
    ID3D11DeviceContext *device_context;
    IDXGISwapChain *swap_chain;
    ID3D11RenderTargetView *render_target;
    ID3D11Buffer *constants;
    ID3D11VertexShader *vertex_shader;
    ID3D11PixelShader *pixel_shader;
    ID3D11PixelShader *texture_shader;
    ID3D11Texture2D *upload_texture;
    ID3D11ShaderResourceView *upload_view;
    ID3D11SamplerState *sampler;
    uint32_t *upload_pixels;
    struct gpu_ring ring;
    ID3D11Query *disjoint;
    ID3D11Query *timestamp_start;
    ID3D11Query *timestamp_end;
};

struct frame_constants {
    float rect[4];
    float color[4];
};

static LONGLONG now_qpc(const struct probe *probe)
{
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    (void)probe;
    return value.QuadPart;
}

static uint64_t elapsed_us(LONGLONG start, LONGLONG end, LONGLONG frequency)
{
    if (end <= start || frequency <= 0)
        return 0;
    return (uint64_t)((end - start) * 1000000 / frequency);
}

static uint64_t wall_us(void)
{
    FILETIME time;
    GetSystemTimePreciseAsFileTime(&time);
    const uint64_t ticks = (uint64_t)time.dwHighDateTime << 32 | time.dwLowDateTime;
    return (ticks - UINT64_C(116444736000000000)) / 10;
}

static void json_escape_copy(char *destination, size_t size, const char *source)
{
    size_t written = 0;
    for (const unsigned char *p = (const unsigned char *)source; *p && written + 1 < size; ++p) {
        if (*p == '"' || *p == '\\') {
            if (written + 2 >= size)
                break;
            destination[written++] = '\\';
            destination[written++] = (char)*p;
        } else if (*p < 0x20) {
            if (written + 6 >= size)
                break;
            const int length = snprintf(destination + written, size - written, "\\u%04x", *p);
            if (length < 0)
                break;
            written += (size_t)length;
        } else {
            destination[written++] = (char)*p;
        }
    }
    destination[written] = '\0';
}

static void emit_json(struct probe *probe, const char *line)
{
    fputs(line, probe->output);
    fputc('\n', probe->output);
    fflush(probe->output);
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

static void baseline_boundary(struct probe *probe, const char *event, const char *name)
{
    if (!probe->baseline)
        return;
    char line[128];
    snprintf(line, sizeof(line), "{\"event\":\"%s\",\"name\":\"%s\",\"wall_us\":%llu}",
        event, name, (unsigned long long)wall_us());
    emit_json(probe, line);
}

static void baseline_series(struct probe *probe, const char *name, const char *metric,
    const struct samples *samples)
{
    if (!probe->baseline)
        return;
    fprintf(probe->output, "{\"event\":\"series\",\"name\":\"%s\",\"metric\":\"%s\",\"samples_us\":[",
        name, metric);
    for (size_t i = 0; i < samples->count; ++i)
        fprintf(probe->output, "%s%llu", i ? "," : "", (unsigned long long)samples->values[i]);
    fputs("]}\n", probe->output);
}

static void fail(struct probe *probe, const char *step, HRESULT status)
{
    char line[MAX_PATH_LENGTH];
    snprintf(line, sizeof(line),
        "{\"event\":\"error\",\"step\":\"%s\",\"hr\":\"%08lx\"}", step,
        (unsigned long)status);
    emit_json(probe, line);
    probe->failures++;
    if (probe->output)
        fclose(probe->output);
    probe->output = NULL;
    exit(1);
}

static void check(struct probe *probe, HRESULT status, const char *step)
{
    if (FAILED(status))
        fail(probe, step, status);
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    struct probe *probe = (struct probe *)GetWindowLongPtrW(window, GWLP_USERDATA);
    (void)wparam;
    (void)lparam;
    if (message == WM_CLOSE && probe)
        probe->quit = true;
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static HWND create_window(struct probe *probe)
{
    const WNDCLASSW window_class = {
        .lpfnWndProc = window_proc,
        .hInstance = GetModuleHandleW(NULL),
        .lpszClassName = L"WineTongGpuStackProbe",
    };
    if (!RegisterClassW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        check(probe, HRESULT_FROM_WIN32(GetLastError()), "register-window");
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rect = {0, 0, (LONG)probe->width, (LONG)probe->height};
    AdjustWindowRect(&rect, style, FALSE);
    const int width = rect.right - rect.left, height = rect.bottom - rect.top;
    wchar_t title[128] = L"WineTong GPU stack probe";
    wchar_t wide_tag[64];
    if (MultiByteToWideChar(CP_UTF8, 0, probe->tag, -1, wide_tag, ARRAY_SIZE(wide_tag)) > 0)
        swprintf(title, ARRAY_SIZE(title), L"WineTong GPU stack probe [%ls]", wide_tag);
    HWND window = CreateWindowW(window_class.lpszClassName, title, style,
        (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
        (GetSystemMetrics(SM_CYSCREEN) - height) / 2,
        width, height, NULL, NULL, window_class.hInstance, NULL);
    if (!window)
        check(probe, HRESULT_FROM_WIN32(GetLastError()), "create-window");
    SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)probe);
    if (probe->no_window)
        ShowWindow(window, SW_SHOWMINNOACTIVE);
    else
        ShowWindow(window, SW_SHOW);
    return window;
}

static ID3DBlob *compile_shader(struct probe *probe, const char *source, const char *profile)
{
    ID3DBlob *blob = NULL, *errors = NULL;
    const HRESULT status = D3DCompile(source, strlen(source), NULL, NULL, NULL, "main",
        profile, 0, 0, &blob, &errors);
    if (errors) {
        if (FAILED(status))
            fputs((const char *)ID3D10Blob_GetBufferPointer(errors), stderr);
        ID3D10Blob_Release(errors);
    }
    check(probe, status, profile);
    return blob;
}

static const char vertex_source[] =
    "cbuffer Frame : register(b0) { float4 rect; float4 color; };\n"
    "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "VSOut main(uint id : SV_VertexID) {\n"
    "  float2 p = float2((id << 1) & 2, id & 2);\n"
    "  VSOut o;\n"
    "  o.pos = float4(rect.xy + p * rect.zw, 0, 1);\n"
    "  o.uv = p;\n"
    "  return o;\n"
    "}\n";

static const char pixel_source[] =
    "cbuffer Frame : register(b0) { float4 rect; float4 color; };\n"
    "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "float4 main(VSOut input) : SV_Target { return color; }\n";

static const char texture_source[] =
    "Texture2D tex : register(t0);\n"
    "SamplerState samp : register(s0);\n"
    "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "float4 main(VSOut input) : SV_Target { return tex.Sample(samp, input.uv); }\n";

typedef HRESULT (WINAPI *CreateDeviceAndSwapChainFn)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL *, UINT, UINT, const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

/* Loaded after the probe sets its own DXVK log variables. Loading d3d11
   through the import table would let DXVK initialize before main and ignore
   the per-run log path. */
static CreateDeviceAndSwapChainFn create_device_and_swap_chain;

static void create_device(struct context *context)
{
    struct probe *probe = context->probe;
    const DXGI_SWAP_CHAIN_DESC swap_desc = {
        .BufferDesc = {
            .Width = probe->width,
            .Height = probe->height,
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .RefreshRate = {60, 1},
        },
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2,
        .OutputWindow = context->window,
        .Windowed = TRUE,
        .SwapEffect = DXGI_SWAP_EFFECT_DISCARD,
    };
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL actual = 0;
    if (!create_device_and_swap_chain)
        fail(probe, "load-d3d11", E_FAIL);
    check(probe, create_device_and_swap_chain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
        levels, ARRAY_SIZE(levels), D3D11_SDK_VERSION, &swap_desc, &context->swap_chain,
        &context->device, &actual, &context->device_context), "device-swap-chain");
    if (actual != D3D_FEATURE_LEVEL_11_0)
        fail(probe, "feature-level", E_FAIL);

    ID3D11Texture2D *back_buffer = NULL;
    check(probe, IDXGISwapChain_GetBuffer(context->swap_chain, 0, &IID_ID3D11Texture2D,
        (void **)&back_buffer), "backbuffer");
    check(probe, ID3D11Device_CreateRenderTargetView(context->device,
        (ID3D11Resource *)back_buffer, NULL, &context->render_target), "render-target");
    ID3D11Texture2D_Release(back_buffer);

    const D3D11_BUFFER_DESC constants_desc = {
        .ByteWidth = sizeof(struct frame_constants),
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
    };
    check(probe, ID3D11Device_CreateBuffer(context->device, &constants_desc, NULL,
        &context->constants), "constant-buffer");

    ID3DBlob *vertex = compile_shader(probe, vertex_source, "vs_5_0");
    ID3DBlob *pixel = compile_shader(probe, pixel_source, "ps_5_0");
    ID3DBlob *texture = compile_shader(probe, texture_source, "ps_5_0");
    check(probe, ID3D11Device_CreateVertexShader(context->device,
        ID3D10Blob_GetBufferPointer(vertex), ID3D10Blob_GetBufferSize(vertex), NULL,
        &context->vertex_shader), "vertex-shader");
    check(probe, ID3D11Device_CreatePixelShader(context->device,
        ID3D10Blob_GetBufferPointer(pixel), ID3D10Blob_GetBufferSize(pixel), NULL,
        &context->pixel_shader), "pixel-shader");
    check(probe, ID3D11Device_CreatePixelShader(context->device,
        ID3D10Blob_GetBufferPointer(texture), ID3D10Blob_GetBufferSize(texture), NULL,
        &context->texture_shader), "texture-shader");
    ID3D10Blob_Release(vertex);
    ID3D10Blob_Release(pixel);
    ID3D10Blob_Release(texture);

    const D3D11_SAMPLER_DESC sampler_desc = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    check(probe, ID3D11Device_CreateSamplerState(context->device, &sampler_desc,
        &context->sampler), "sampler");

    for (unsigned i = 0; i < EVENT_SLOTS; ++i) {
        const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
        check(probe, ID3D11Device_CreateQuery(context->device, &query_desc,
            &context->ring.queries[i]), "event-query");
    }
    const D3D11_QUERY_DESC disjoint_desc = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    const D3D11_QUERY_DESC timestamp_desc = {D3D11_QUERY_TIMESTAMP, 0};
    if (FAILED(ID3D11Device_CreateQuery(context->device, &disjoint_desc, &context->disjoint)))
        context->disjoint = NULL;
    if (FAILED(ID3D11Device_CreateQuery(context->device, &timestamp_desc,
        &context->timestamp_start)))
        context->timestamp_start = NULL;
    if (FAILED(ID3D11Device_CreateQuery(context->device, &timestamp_desc,
        &context->timestamp_end)))
        context->timestamp_end = NULL;
}

static void create_upload_texture(struct context *context)
{
    struct probe *probe = context->probe;
    context->upload_pixels = malloc((size_t)UPLOAD_WIDTH * UPLOAD_HEIGHT * sizeof(uint32_t));
    if (!context->upload_pixels)
        fail(probe, "upload-pixels", E_OUTOFMEMORY);
    for (unsigned y = 0; y < UPLOAD_HEIGHT; ++y) {
        for (unsigned x = 0; x < UPLOAD_WIDTH; ++x) {
            const unsigned r = x * 255 / UPLOAD_WIDTH;
            const unsigned g = y * 255 / UPLOAD_HEIGHT;
            context->upload_pixels[(size_t)y * UPLOAD_WIDTH + x] =
                0xff000000u | (r << 16) | (g << 8) | 0x40u;
        }
    }
    const D3D11_TEXTURE2D_DESC desc = {
        .Width = UPLOAD_WIDTH,
        .Height = UPLOAD_HEIGHT,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE,
    };
    const D3D11_SUBRESOURCE_DATA initial = {
        .pSysMem = context->upload_pixels,
        .SysMemPitch = UPLOAD_WIDTH * sizeof(uint32_t),
    };
    check(probe, ID3D11Device_CreateTexture2D(context->device, &desc, &initial,
        &context->upload_texture), "upload-texture");
    check(probe, ID3D11Device_CreateShaderResourceView(context->device,
        (ID3D11Resource *)context->upload_texture, NULL, &context->upload_view), "upload-view");
}

static void __attribute__((unused)) release_context(struct context *context)
{
    if (context->timestamp_end)
        ID3D11Query_Release(context->timestamp_end);
    if (context->timestamp_start)
        ID3D11Query_Release(context->timestamp_start);
    if (context->disjoint)
        ID3D11Query_Release(context->disjoint);
    for (unsigned i = 0; i < EVENT_SLOTS; ++i)
        if (context->ring.queries[i])
            ID3D11Query_Release(context->ring.queries[i]);
    if (context->sampler)
        ID3D11SamplerState_Release(context->sampler);
    if (context->upload_view)
        ID3D11ShaderResourceView_Release(context->upload_view);
    if (context->upload_texture)
        ID3D11Texture2D_Release(context->upload_texture);
    free(context->upload_pixels);
    if (context->texture_shader)
        ID3D11PixelShader_Release(context->texture_shader);
    if (context->pixel_shader)
        ID3D11PixelShader_Release(context->pixel_shader);
    if (context->vertex_shader)
        ID3D11VertexShader_Release(context->vertex_shader);
    if (context->constants)
        ID3D11Buffer_Release(context->constants);
    if (context->render_target)
        ID3D11RenderTargetView_Release(context->render_target);
    if (context->swap_chain)
        IDXGISwapChain_Release(context->swap_chain);
    if (context->device_context)
        ID3D11DeviceContext_Release(context->device_context);
    if (context->device)
        ID3D11Device_Release(context->device);
}

static void pump_messages(struct probe *probe)
{
    MSG message;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT)
            probe->quit = true;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

static void gpu_ring_drain_slot(struct context *context, unsigned slot, struct samples *sink)
{
    if (!context->ring.active[slot])
        return;
    ID3D11Asynchronous *async = (ID3D11Asynchronous *)context->ring.queries[slot];
    const ULONGLONG deadline = GetTickCount64() + 5000;
    HRESULT status;
    while ((status = ID3D11DeviceContext_GetData(context->device_context, async, NULL, 0, 0)) ==
           S_FALSE && GetTickCount64() < deadline)
        Sleep(0);
    if (status == S_OK)
        samples_add(sink, elapsed_us(context->ring.submitted[slot], now_qpc(context->probe),
            context->probe->frequency));
    context->ring.active[slot] = false;
}

static void gpu_ring_poll(struct context *context, struct samples *sink)
{
    for (unsigned i = 0; i < EVENT_SLOTS; ++i)
        if (context->ring.active[i] &&
            ID3D11DeviceContext_GetData(context->device_context,
                (ID3D11Asynchronous *)context->ring.queries[i], NULL, 0, 0) == S_OK) {
            samples_add(sink, elapsed_us(context->ring.submitted[i], now_qpc(context->probe),
                context->probe->frequency));
            context->ring.active[i] = false;
        }
}

static void gpu_ring_submit(struct context *context, unsigned slot, struct samples *sink)
{
    gpu_ring_drain_slot(context, slot, sink);
    context->ring.submitted[slot] = now_qpc(context->probe);
    context->ring.active[slot] = true;
    ID3D11DeviceContext_End(context->device_context,
        (ID3D11Asynchronous *)context->ring.queries[slot]);
}

static void gpu_ring_drain(struct context *context, struct samples *sink)
{
    for (unsigned i = 0; i < EVENT_SLOTS; ++i)
        gpu_ring_drain_slot(context, i, sink);
}

static void update_constants(struct context *context, const float rect[4], const float color[4])
{
    struct frame_constants constants;
    memcpy(constants.rect, rect, sizeof(constants.rect));
    memcpy(constants.color, color, sizeof(constants.color));
    ID3D11DeviceContext_UpdateSubresource(context->device_context,
        (ID3D11Resource *)context->constants, 0, NULL, &constants, 0, 0);
}

static void fill_upload_texture(struct context *context, unsigned frame)
{
    /* Change one row so UpdateSubresource cannot deduplicate anything, and
       draw a moving bright bar so the window shows that uploads arrive. */
    const unsigned row = (frame * 7) % UPLOAD_HEIGHT;
    const unsigned bar = (frame * 17) % UPLOAD_WIDTH;
    for (unsigned x = 0; x < UPLOAD_WIDTH; ++x) {
        const bool lit = (x + bar) % UPLOAD_WIDTH < 32;
        const uint32_t value = lit ? 0xff202020u :
            (0xff000000u | ((uint32_t)(x * 255 / UPLOAD_WIDTH) << 16) |
                ((uint32_t)(row * 255 / UPLOAD_HEIGHT) << 8) | 0x40u);
        context->upload_pixels[(size_t)row * UPLOAD_WIDTH + x] = value;
    }
}

static void draw_frame(struct context *context, const float rect[4], const float color[4],
    unsigned draws, bool upload)
{
    struct probe *probe = context->probe;
    const D3D11_VIEWPORT viewport = {
        .Width = (float)probe->width,
        .Height = (float)probe->height,
        .MaxDepth = 1,
    };
    ID3D11DeviceContext_RSSetViewports(context->device_context, 1, &viewport);
    ID3D11DeviceContext_OMSetRenderTargets(context->device_context, 1,
        &context->render_target, NULL);
    ID3D11DeviceContext_VSSetShader(context->device_context, context->vertex_shader, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(context->device_context, 0, 1, &context->constants);
    ID3D11DeviceContext_PSSetConstantBuffers(context->device_context, 0, 1, &context->constants);
    if (upload) {
        ID3D11DeviceContext_PSSetShader(context->device_context, context->texture_shader, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(context->device_context, 0, 1, &context->upload_view);
        ID3D11DeviceContext_PSSetSamplers(context->device_context, 0, 1, &context->sampler);
    } else {
        ID3D11DeviceContext_PSSetShader(context->device_context, context->pixel_shader, NULL, 0);
    }
    update_constants(context, rect, color);
    ID3D11DeviceContext_IASetPrimitiveTopology(context->device_context,
        D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (unsigned i = 0; i < draws; ++i)
        ID3D11DeviceContext_Draw(context->device_context, 3, 0);
}

static void run_phase(struct context *context, struct phase *phase, const char *name,
    unsigned draws, bool upload, unsigned sync_interval)
{
    struct probe *probe = context->probe;
    const LONGLONG frequency = probe->frequency;
    const uint64_t total_ms = (uint64_t)probe->seconds * 1000 + probe->warmup_ms;
    const uint64_t measure_at = probe->warmup_ms;
    float background[4] = {0.05f, 0.105f, 0.21f, 1};
    const float rect[4] = {-0.95f, -0.95f, 0.1f, 0.1f};
    const float upload_marker[4] = {-0.85f, -0.75f, 0.45f, 0.45f};
    ID3D11RasterizerState *upload_rasterizer = NULL;
    if (probe->baseline && upload) {
        const D3D11_RASTERIZER_DESC desc = {
            .FillMode = D3D11_FILL_SOLID,
            .CullMode = D3D11_CULL_NONE,
            .DepthClipEnable = TRUE,
        };
        check(probe, ID3D11Device_CreateRasterizerState(context->device, &desc, &upload_rasterizer),
            "upload-rasterizer");
        ID3D11DeviceContext_RSSetState(context->device_context, upload_rasterizer);
    }
    bool measuring = false;
    uint64_t last_present = 0;
    uint64_t started = 0;
    unsigned frame = 0;
    const ULONGLONG begin = GetTickCount64();

    for (unsigned i = 0; i < EVENT_SLOTS; ++i)
        context->ring.active[i] = false;
    context->ring.next = 0;
    if (context->disjoint && context->timestamp_start && context->timestamp_end) {
        ID3D11DeviceContext_Begin(context->device_context,
            (ID3D11Asynchronous *)context->disjoint);
        ID3D11DeviceContext_End(context->device_context,
            (ID3D11Asynchronous *)context->timestamp_start);
    }

    for (;;) {
        pump_messages(probe);
        if (probe->quit)
            break;
        const uint64_t now = GetTickCount64() - begin;
        if (!measuring && now >= measure_at) {
            measuring = true;
            started = GetTickCount64();
            baseline_boundary(probe, "begin", name);
        }
        if (now >= total_ms)
            break;
        const float pulse = (float)((now % 4000) < 2000 ? (now % 2000) : (4000 - (now % 4000))) / 2000.0f;
        const float color[4] = {0.2f + 0.6f * pulse, 0.5f, 0.9f - 0.5f * pulse, 1};
        if (probe->baseline) {
            static const float levels[][3] = {{0.72f, 0.17f, 0.31f}, {0.14f, 0.64f, 0.44f}, {0.26f, 0.31f, 0.76f}};
            memcpy(background, levels[frame % 3], sizeof(levels[0]));
        }
        if (upload) {
            fill_upload_texture(context, frame);
            const LONGLONG before_upload = now_qpc(probe);
            ID3D11DeviceContext_UpdateSubresource(context->device_context,
                (ID3D11Resource *)context->upload_texture, 0, NULL, context->upload_pixels,
                UPLOAD_WIDTH * sizeof(uint32_t), 0);
            const LONGLONG after_upload = now_qpc(probe);
            if (measuring)
                samples_add(&phase->upload, elapsed_us(before_upload, after_upload, frequency));
        }
        const LONGLONG before_draw = now_qpc(probe);
        ID3D11DeviceContext_ClearRenderTargetView(context->device_context,
            context->render_target, background);
        if (draws || upload)
            draw_frame(context, upload_rasterizer ? upload_marker : rect, color, draws, upload);
        const LONGLONG after_draw = now_qpc(probe);
        gpu_ring_submit(context, context->ring.next, &phase->gpu);
        context->ring.next = (context->ring.next + 1) % EVENT_SLOTS;
        const LONGLONG before_present = now_qpc(probe);
        const HRESULT present_status = IDXGISwapChain_Present(context->swap_chain,
            sync_interval, 0);
        const LONGLONG after_present = now_qpc(probe);
        if (FAILED(present_status))
            fail(probe, "present", present_status);
        if (measuring && present_status == S_OK) {
            if (last_present)
                samples_add(&phase->frame, elapsed_us(last_present, after_present, frequency));
            last_present = after_present;
            samples_add(&phase->draw, elapsed_us(before_draw, after_draw, frequency));
            samples_add(&phase->present, elapsed_us(before_present, after_present, frequency));
            phase->frames++;
        }
        gpu_ring_poll(context, &phase->gpu);
        ++frame;
    }
    phase->duration_ms = measuring ? GetTickCount64() - started : 0;
    baseline_boundary(probe, "end", name);
    if (upload_rasterizer) {
        ID3D11DeviceContext_RSSetState(context->device_context, NULL);
        ID3D11RasterizerState_Release(upload_rasterizer);
    }
    gpu_ring_drain(context, &phase->gpu);
    if (context->disjoint && context->timestamp_start && context->timestamp_end) {
        ID3D11DeviceContext_End(context->device_context,
            (ID3D11Asynchronous *)context->timestamp_end);
        ID3D11DeviceContext_End(context->device_context,
            (ID3D11Asynchronous *)context->disjoint);
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {0};
        UINT64 start = 0, end = 0;
        const ULONGLONG deadline = GetTickCount64() + 5000;
        HRESULT status;
        while ((status = ID3D11DeviceContext_GetData(context->device_context,
            (ID3D11Asynchronous *)context->disjoint, &disjoint, sizeof(disjoint), 0)) == S_FALSE &&
            GetTickCount64() < deadline)
            Sleep(0);
        if (measuring && status == S_OK && !disjoint.Disjoint &&
            S_OK == ID3D11DeviceContext_GetData(context->device_context,
                (ID3D11Asynchronous *)context->timestamp_start, &start, sizeof(start), 0) &&
            S_OK == ID3D11DeviceContext_GetData(context->device_context,
                (ID3D11Asynchronous *)context->timestamp_end, &end, sizeof(end), 0) &&
            end >= start) {
            phase->gpu_time_ms = (double)(end - start) * 1000.0 /
                (double)disjoint.Frequency;
            phase->has_gpu_time = true;
        }
    }
    baseline_series(probe, name, "frame", &phase->frame);
    baseline_series(probe, name, "draw", &phase->draw);
    baseline_series(probe, name, "present", &phase->present);
    baseline_series(probe, name, "upload", &phase->upload);
    baseline_series(probe, name, "gpu_event", &phase->gpu);
    samples_sort(&phase->frame);
    samples_sort(&phase->draw);
    samples_sort(&phase->present);
    samples_sort(&phase->upload);
    samples_sort(&phase->gpu);
    (void)name;
}

static void emit_phase(struct probe *probe, const char *name, const struct phase *phase, unsigned draws,
    bool upload, unsigned sync_interval)
{
    char line[MAX_PATH_LENGTH * 2];
    const double fps = phase->duration_ms ? (double)phase->frames * 1000.0 / (double)phase->duration_ms : 0;
    snprintf(line, sizeof(line),
        "{\"event\":\"phase\",\"name\":\"%s\",\"draws\":%u,\"upload\":%u,\"vsync\":%u,"
        "\"seconds\":%u,\"frames\":%u,\"duration_ms\":%llu,\"fps\":%.1f,"
        "\"frame_p50_us\":%llu,\"frame_p95_us\":%llu,\"frame_max_us\":%llu,"
        "\"draw_p50_us\":%llu,\"draw_p95_us\":%llu,\"draw_max_us\":%llu,"
        "\"present_p50_us\":%llu,\"present_p95_us\":%llu,\"present_max_us\":%llu,"
        "\"upload_p50_us\":%llu,\"upload_p95_us\":%llu,"
        "\"gpu_p50_us\":%llu,\"gpu_p95_us\":%llu,\"gpu_max_us\":%llu,\"gpu_samples\":%zu,"
        "\"gpu_time_ms\":%.3f,\"has_gpu_time\":%u}",
        name, draws, upload ? 1 : 0, sync_interval, probe->seconds, phase->frames,
        (unsigned long long)phase->duration_ms, fps,
        (unsigned long long)samples_percentile(&phase->frame, 50),
        (unsigned long long)samples_percentile(&phase->frame, 95),
        (unsigned long long)samples_max(&phase->frame),
        (unsigned long long)samples_percentile(&phase->draw, 50),
        (unsigned long long)samples_percentile(&phase->draw, 95),
        (unsigned long long)samples_max(&phase->draw),
        (unsigned long long)samples_percentile(&phase->present, 50),
        (unsigned long long)samples_percentile(&phase->present, 95),
        (unsigned long long)samples_max(&phase->present),
        (unsigned long long)samples_percentile(&phase->upload, 50),
        (unsigned long long)samples_percentile(&phase->upload, 95),
        (unsigned long long)samples_percentile(&phase->gpu, 50),
        (unsigned long long)samples_percentile(&phase->gpu, 95),
        (unsigned long long)samples_max(&phase->gpu), phase->gpu.count,
        phase->gpu_time_ms, phase->has_gpu_time ? 1 : 0);
    emit_json(probe, line);
}

static void run_collect_phase(struct context *context, const char *name, unsigned draws, bool upload,
    unsigned sync_interval)
{
    struct phase phase;
    memset(&phase, 0, sizeof(phase));
    samples_init(&phase.frame);
    samples_init(&phase.draw);
    samples_init(&phase.present);
    samples_init(&phase.upload);
    samples_init(&phase.gpu);
    run_phase(context, &phase, name, draws, upload, sync_interval);
    emit_phase(context->probe, name, &phase, draws, upload, sync_interval);
    samples_free(&phase.frame);
    samples_free(&phase.draw);
    samples_free(&phase.present);
    samples_free(&phase.upload);
    samples_free(&phase.gpu);
}

static void run_compile_phase(struct context *context)
{
    struct probe *probe = context->probe;
    ID3DBlob *blobs[COMPILE_SHADERS] = {0};
    struct samples cold, warm;
    samples_init(&cold);
    samples_init(&warm);
    char source[1024];
    const ULONGLONG setup_begin = GetTickCount64();
    for (unsigned i = 0; i < COMPILE_SHADERS; ++i) {
        snprintf(source, sizeof(source),
            "cbuffer Frame : register(b0) { float4 rect; float4 color; };\n"
            "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
            "float4 main(VSOut input) : SV_Target {\n"
            "  float k = %u.0;\n"
            "  float3 c = frac(input.uv.xyx * float3(k, k + 1.0, k + 2.0));\n"
            "  return float4(c, 1.0);\n"
            "}\n", probe->compile_seed + i + 1);
        blobs[i] = compile_shader(probe, source, "ps_5_0");
    }
    const ULONGLONG setup_ms = GetTickCount64() - setup_begin;
    char line[MAX_PATH_LENGTH];
    snprintf(line, sizeof(line), "{\"event\":\"compile_setup\",\"count\":%u,\"duration_ms\":%llu}",
        COMPILE_SHADERS, (unsigned long long)setup_ms);
    emit_json(probe, line);

    const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *event = NULL;
    check(probe, ID3D11Device_CreateQuery(context->device, &query_desc, &event), "compile-event");
    const float background[4] = {0.02f, 0.02f, 0.05f, 1};
    const float rect[4] = {-1, -1, 2, 2};
    const float color[4] = {1, 1, 1, 1};
    for (unsigned pass = 0; pass < 2; ++pass) {
        struct samples *sink = pass ? &warm : &cold;
        const char *phase_name = pass ? "compile-warm" : "compile-cold";
        baseline_boundary(probe, "begin", phase_name);
        for (unsigned i = 0; i < COMPILE_SHADERS; ++i) {
            pump_messages(probe);
            if (probe->quit)
                break;
            ID3D11DeviceContext_ClearRenderTargetView(context->device_context,
                context->render_target, background);
            ID3D11DeviceContext_OMSetRenderTargets(context->device_context, 1,
                &context->render_target, NULL);
            ID3D11DeviceContext_VSSetShader(context->device_context, context->vertex_shader, NULL, 0);
            ID3D11DeviceContext_VSSetConstantBuffers(context->device_context, 0, 1, &context->constants);
            ID3D11DeviceContext_PSSetConstantBuffers(context->device_context, 0, 1, &context->constants);
            update_constants(context, rect, color);
            const LONGLONG before = now_qpc(probe);
            ID3D11PixelShader *shader = NULL;
            check(probe, ID3D11Device_CreatePixelShader(context->device,
                ID3D10Blob_GetBufferPointer(blobs[i]), ID3D10Blob_GetBufferSize(blobs[i]),
                NULL, &shader), "compile-shader");
            ID3D11DeviceContext_PSSetShader(context->device_context, shader, NULL, 0);
            ID3D11DeviceContext_IASetPrimitiveTopology(context->device_context,
                D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_Draw(context->device_context, 3, 0);
            ID3D11DeviceContext_Flush(context->device_context);
            ID3D11DeviceContext_End(context->device_context, (ID3D11Asynchronous *)event);
            const ULONGLONG deadline = GetTickCount64() + 5000;
            HRESULT status;
            while ((status = ID3D11DeviceContext_GetData(context->device_context,
                (ID3D11Asynchronous *)event, NULL, 0, 0)) == S_FALSE &&
                GetTickCount64() < deadline)
                Sleep(0);
            const LONGLONG after = now_qpc(probe);
            if (status == S_OK)
                samples_add(sink, elapsed_us(before, after, probe->frequency));
            ID3D11PixelShader_Release(shader);
        }
        baseline_boundary(probe, "end", phase_name);
    }
    ID3D11Query_Release(event);
    for (unsigned i = 0; i < COMPILE_SHADERS; ++i)
        ID3D10Blob_Release(blobs[i]);
    baseline_series(probe, "compile-cold", "compile", &cold);
    baseline_series(probe, "compile-warm", "compile", &warm);
    samples_sort(&cold);
    samples_sort(&warm);
    char cold_line[MAX_PATH_LENGTH], warm_line[MAX_PATH_LENGTH];
    snprintf(cold_line, sizeof(cold_line),
        "{\"event\":\"compile\",\"pass\":\"cold\",\"count\":%zu,\"p50_ms\":%.3f,"
        "\"p95_ms\":%.3f,\"max_ms\":%.3f}", cold.count,
        samples_percentile(&cold, 50) / 1000.0, samples_percentile(&cold, 95) / 1000.0,
        samples_max(&cold) / 1000.0);
    snprintf(warm_line, sizeof(warm_line),
        "{\"event\":\"compile\",\"pass\":\"warm\",\"count\":%zu,\"p50_ms\":%.3f,"
        "\"p95_ms\":%.3f,\"max_ms\":%.3f}", warm.count,
        samples_percentile(&warm, 50) / 1000.0, samples_percentile(&warm, 95) / 1000.0,
        samples_max(&warm) / 1000.0);
    emit_json(probe, cold_line);
    emit_json(probe, warm_line);
    samples_free(&cold);
    samples_free(&warm);
}

static void dll_version(const wchar_t *name, char *output, size_t size)
{
    HMODULE module = GetModuleHandleW(name);
    if (!module)
        module = LoadLibraryW(name);
    if (!module) {
        snprintf(output, size, "missing");
        return;
    }
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(module, path, MAX_PATH)) {
        snprintf(output, size, "unknown");
        return;
    }
    DWORD ignored = 0;
    const DWORD length = GetFileVersionInfoSizeW(path, &ignored);
    if (!length) {
        snprintf(output, size, "unknown");
        return;
    }
    void *data = malloc(length);
    if (!data) {
        snprintf(output, size, "unknown");
        return;
    }
    if (GetFileVersionInfoW(path, 0, length, data)) {
        VS_FIXEDFILEINFO *info = NULL;
        UINT info_length = 0;
        if (VerQueryValueW(data, L"\\", (void **)&info, &info_length) &&
            info_length >= sizeof(*info))
            snprintf(output, size, "%u.%u.%u.%u", HIWORD(info->dwFileVersionMS),
                LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS),
                LOWORD(info->dwFileVersionLS));
        else
            snprintf(output, size, "unknown");
    } else {
        snprintf(output, size, "unknown");
    }
    free(data);
}

static void env_string(const char *name, char *output, size_t size)
{
    const DWORD length = GetEnvironmentVariableA(name, output, (DWORD)size);
    if (!length || length >= size)
        snprintf(output, size, "");
}

static void emit_device(struct context *context)
{
    struct probe *probe = context->probe;
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC description;
    char adapter_name[256] = "unknown";
    unsigned vendor_id = 0, device_id = 0;
    memset(&description, 0, sizeof(description));
    if (SUCCEEDED(ID3D11Device_QueryInterface(context->device, &IID_IDXGIDevice,
        (void **)&dxgi_device)) && dxgi_device) {
        if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi_device, &adapter)) && adapter) {
            if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &description))) {
                WideCharToMultiByte(CP_UTF8, 0, description.Description, -1, adapter_name,
                    sizeof(adapter_name), NULL, NULL);
                vendor_id = description.VendorId;
                device_id = description.DeviceId;
            }
            IDXGIAdapter_Release(adapter);
        }
        IDXGIDevice_Release(dxgi_device);
    }
    char d3d11_version[64], dxgi_version[64], dxvk_hud[256], overrides[256], dxvk_config[256];
    dll_version(L"d3d11.dll", d3d11_version, sizeof(d3d11_version));
    dll_version(L"dxgi.dll", dxgi_version, sizeof(dxgi_version));
    env_string("DXVK_HUD", dxvk_hud, sizeof(dxvk_hud));
    env_string("WINEDLLOVERRIDES", overrides, sizeof(overrides));
    env_string("DXVK_CONFIG", dxvk_config, sizeof(dxvk_config));
    SYSTEM_INFO system_info;
    GetNativeSystemInfo(&system_info);
    char tag_escaped[128], adapter_escaped[512], d3d11_escaped[128], dxgi_escaped[128];
    char hud_escaped[512], overrides_escaped[512], config_escaped[512];
    json_escape_copy(tag_escaped, sizeof(tag_escaped), probe->tag);
    json_escape_copy(adapter_escaped, sizeof(adapter_escaped), adapter_name);
    json_escape_copy(d3d11_escaped, sizeof(d3d11_escaped), d3d11_version);
    json_escape_copy(dxgi_escaped, sizeof(dxgi_escaped), dxgi_version);
    json_escape_copy(hud_escaped, sizeof(hud_escaped), dxvk_hud);
    json_escape_copy(overrides_escaped, sizeof(overrides_escaped), overrides);
    json_escape_copy(config_escaped, sizeof(config_escaped), dxvk_config);
    char line[MAX_PATH_LENGTH * 2];
    snprintf(line, sizeof(line),
        "{\"event\":\"device\",\"schema\":1,\"tag\":\"%s\",\"arch\":\"%s\","
        "\"adapter\":\"%s\",\"vendor_id\":%u,\"device_id\":%u,"
        "\"d3d11_version\":\"%s\",\"dxgi_version\":\"%s\","
        "\"feature_level\":\"%04x\",\"screen\":\"%dx%d\",\"processors\":%u,"
        "\"dxvk_hud\":\"%s\",\"winedlloverrides\":\"%s\",\"dxvk_config\":\"%s\","
        "\"seconds\":%u,\"warmup_ms\":%u,\"compile_seed\":%u}",
        tag_escaped, sizeof(void *) == 8 ? "x86_64" : "i686", adapter_escaped, vendor_id,
        device_id, d3d11_escaped, dxgi_escaped, D3D_FEATURE_LEVEL_11_0,
        GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
        (unsigned)system_info.dwNumberOfProcessors, hud_escaped, overrides_escaped,
        config_escaped, probe->seconds, probe->warmup_ms, probe->compile_seed);
    emit_json(probe, line);
}

static bool default_output_path(struct probe *probe, char *path, size_t size)
{
    char module[MAX_PATH];
    if (!GetModuleFileNameA(NULL, module, MAX_PATH))
        return false;
    char *separator = strrchr(module, '\\');
    if (separator)
        separator[1] = '\0';
    else
        module[0] = '\0';
    SYSTEMTIME now;
    GetLocalTime(&now);
    const int written = snprintf(path, size, "%sgpu-stack-%s-%s-%04d%02d%02d-%02d%02d%02d.jsonl",
        module, probe->tag, sizeof(void *) == 8 ? "x86_64" : "i686", now.wYear, now.wMonth,
        now.wDay, now.wHour, now.wMinute, now.wSecond);
    if (written < 0 || (size_t)written >= size)
        return false;
    return true;
}

static void parse_options(struct probe *probe, int argc, char **argv, char *output, size_t output_size)
{
    probe->seconds = DEFAULT_SECONDS;
    probe->warmup_ms = DEFAULT_WARMUP_MS;
    probe->width = DEFAULT_WIDTH;
    probe->height = DEFAULT_HEIGHT;
    probe->run_clear = probe->run_draws = probe->run_upload = probe->run_compile = true;
    strcpy(probe->tag, "run");
    const char *only = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--tag") && i + 1 < argc) {
            snprintf(probe->tag, sizeof(probe->tag), "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
            snprintf(output, output_size, "%s", argv[++i]);
        } else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) {
            probe->seconds = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--quick")) {
            probe->seconds = QUICK_SECONDS;
            probe->warmup_ms = 500;
        } else if (!strcmp(argv[i], "--only") && i + 1 < argc) {
            only = argv[++i];
        } else if (!strcmp(argv[i], "--width") && i + 1 < argc) {
            probe->width = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--height") && i + 1 < argc) {
            probe->height = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (!strcmp(argv[i], "--no-window")) {
            probe->no_window = true;
        } else if (!strcmp(argv[i], "--baseline") && i + 1 < argc) {
            probe->baseline = true;
            probe->compile_seed = (unsigned)strtoul(argv[++i], NULL, 10);
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            exit(2);
        }
    }
    if (probe->seconds < 1)
        probe->seconds = 1;
    if (probe->seconds > 60)
        probe->seconds = 60;
    if (probe->width < 64)
        probe->width = 64;
    if (probe->height < 64)
        probe->height = 64;
    if (only) {
        probe->run_clear = strstr(only, "clear") != NULL;
        probe->run_draws = strstr(only, "draws") != NULL;
        probe->run_upload = strstr(only, "upload") != NULL;
        probe->run_compile = strstr(only, "compile") != NULL;
    }
    if (!output[0] && !default_output_path(probe, output, output_size)) {
        fprintf(stderr, "cannot derive the output path\n");
        exit(2);
    }
}

#define DXVK_LOG_GUARD L"WINETONG_GPU_PROBE_DXVK_LOG"

/* DXVK reads DXVK_LOG_PATH when its DLL loads, and Wine's SetEnvironmentVariable
   does not update the CRT environment that an already loaded DLL snapshots.
   Relaunch once with the variables present at process creation so the debug
   log reaches disk even when the control service sets DXVK_LOG_PATH=none.
   The guard variable keeps the child from relaunching again. */
static int relaunch_with_dxvk_log(void)
{
    wchar_t guard[2];
    if (GetEnvironmentVariableW(DXVK_LOG_GUARD, guard, ARRAY_SIZE(guard)) != 0)
        return -1;
    wchar_t exe[MAX_PATH_LENGTH];
    if (!GetModuleFileNameW(NULL, exe, ARRAY_SIZE(exe))) {
        fprintf(stderr, "cannot resolve the probe path\n");
        return -1;
    }
    SetEnvironmentVariableW(L"DXVK_LOG_PATH", L"Z:\\ruri2");
    SetEnvironmentVariableW(L"DXVK_LOG_LEVEL", L"debug");
    SetEnvironmentVariableW(L"WINEDEBUG", L"+winevulkan");
    SetEnvironmentVariableW(L"VK_LOADER_DEBUG", L"error,warn");
    SetEnvironmentVariableW(DXVK_LOG_GUARD, L"1");
    STARTUPINFOW startup = {0};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {0};
    if (!CreateProcessW(exe, GetCommandLineW(), NULL, NULL, TRUE, 0, NULL, NULL,
            &startup, &process)) {
        fprintf(stderr, "cannot relaunch the probe: %lu\n", GetLastError());
        return -1;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 2;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return (int)code;
}

int main(int argc, char **argv)
{
    struct probe probe = {0};
    char output[MAX_PATH_LENGTH] = {0};
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        fprintf(stderr, "performance counter unavailable\n");
        return 2;
    }
    probe.frequency = frequency.QuadPart;
    parse_options(&probe, argc, argv, output, sizeof(output));
    const int relaunched = probe.baseline ? -1 : relaunch_with_dxvk_log();
    if (relaunched >= 0)
        return relaunched;
    const HMODULE d3d11 = LoadLibraryA("d3d11.dll");
    if (!d3d11) {
        fprintf(stderr, "cannot load d3d11.dll\n");
        return 2;
    }
    create_device_and_swap_chain = (CreateDeviceAndSwapChainFn)GetProcAddress(d3d11,
        "D3D11CreateDeviceAndSwapChain");
    if (!create_device_and_swap_chain) {
        fprintf(stderr, "d3d11.dll lacks D3D11CreateDeviceAndSwapChain\n");
        return 2;
    }
    probe.output = fopen(output, "wb");
    if (!probe.output) {
        fprintf(stderr, "cannot open %s\n", output);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WINETONG_GPU_STACK_RESULT %s\n", output);
    fflush(stdout);

    struct context context = {0};
    context.probe = &probe;
    context.window = create_window(&probe);
    create_device(&context);
    create_upload_texture(&context);
    emit_device(&context);

    if (probe.run_clear) {
        run_collect_phase(&context, "clear-vsync0", 0, false, 0);
        run_collect_phase(&context, "clear-vsync1", 0, false, 1);
    }
    if (probe.run_draws) {
        static const unsigned draw_counts[] = {1, 10, 100, 1000};
        char name[32];
        for (unsigned i = 0; i < ARRAY_SIZE(draw_counts); ++i) {
            snprintf(name, sizeof(name), "draws-%u", draw_counts[i]);
            run_collect_phase(&context, name, draw_counts[i], false, 0);
        }
    }
    if (probe.run_upload)
        run_collect_phase(&context, "upload", 1, true, 0);
    if (probe.run_compile)
        run_compile_phase(&context);

    char done[MAX_PATH_LENGTH];
    snprintf(done, sizeof(done), "{\"event\":\"done\",\"failures\":%u,\"tag\":\"%s\"}",
        probe.quit ? 1 : probe.failures, probe.tag);
    emit_json(&probe, done);
    fclose(probe.output);
    /* WineD3D can block for seconds in the device/swap-chain release path
       after the last present. Every result is already on disk, so exit the
       process instead of waiting for the COM teardown. */
    ExitProcess(probe.quit ? 1 : (probe.failures ? 1 : 0));
}
