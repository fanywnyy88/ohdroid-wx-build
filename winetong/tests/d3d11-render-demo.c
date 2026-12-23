/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Visible D3D11 render demo for WineTong.
 *
 * Draws an animated plasma background and a rotating color triangle through
 * whichever d3d11.dll is active (DXVK when the DXVK renderer is selected).
 * It exists to show that the Venus/DXVK path reaches the screen, not to
 * measure performance; gpu-stack-probe.c covers the timing side.
 *
 * Usage (Wine command line or double-click):
 *   d3d11-render-demo-x86_64.exe [--seconds N]
 *
 * Default run time is 120 seconds or until the window is closed.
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

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

struct demo {
    HWND window;
    unsigned width;
    unsigned height;
    unsigned seconds;
    bool quit;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain *swap_chain;
    ID3D11RenderTargetView *target;
    ID3D11RasterizerState *rasterizer;
    ID3D11Buffer *constants;
    ID3D11VertexShader *background_vs;
    ID3D11PixelShader *background_ps;
    ID3D11VertexShader *triangle_vs;
    ID3D11PixelShader *triangle_ps;
    ID3D11InputLayout *layout;
    ID3D11Buffer *vertices;
};

struct constants {
    float time;
    float aspect;
    float pad[2];
};

struct vertex {
    float pos[2];
    float color[3];
};

static const char background_source[] =
    "cbuffer Demo : register(b0) { float time; float aspect; float2 pad; };\n"
    "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "VSOut main(uint id : SV_VertexID) {\n"
    "  float2 p = float2((id << 1) & 2, id & 2);\n"
    "  VSOut o; o.pos = float4(p * 2 - 1, 0, 1); o.uv = p; return o;\n"
    "}\n";

static const char background_pixel_source[] =
    "cbuffer Demo : register(b0) { float time; float aspect; float2 pad; };\n"
    "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "float4 main(VSOut input) : SV_Target {\n"
    "  float2 uv = input.uv;\n"
    "  float3 wave = float3(uv.x * 5.0, uv.y * 5.0, (uv.x + uv.y) * 2.5);\n"
    "  float3 color = 0.5 + 0.5 * cos(time * 1.2 + wave + float3(0, 2, 4));\n"
    "  float vignette = 1.0 - 0.35 * length(uv - 0.5);\n"
    "  return float4(color * vignette, 1);\n"
    "}\n";

static const char triangle_source[] =
    "cbuffer Demo : register(b0) { float time; float aspect; float2 pad; };\n"
    "struct VSIn { float2 pos : POSITION; float3 color : COLOR; };\n"
    "struct VSOut { float4 pos : SV_POSITION; float3 color : COLOR; };\n"
    "VSOut main(VSIn input) {\n"
    "  float a = time * 0.9;\n"
    "  float s = sin(a), c = cos(a);\n"
    "  float2 p = float2(input.pos.x * c - input.pos.y * s,\n"
    "                    input.pos.x * s + input.pos.y * c);\n"
    "  p.x /= aspect;\n"
    "  VSOut o; o.pos = float4(p, 0, 1); o.color = input.color; return o;\n"
    "}\n";

static const char triangle_pixel_source[] =
    "struct VSOut { float4 pos : SV_POSITION; float3 color : COLOR; };\n"
    "float4 main(VSOut input) : SV_Target { return float4(input.color, 1); }\n";

static void fail(const char *step, HRESULT status)
{
    fprintf(stderr, "d3d11-render-demo: %s failed hr=%08lx\n", step,
        (unsigned long)status);
    exit(1);
}

static void check(HRESULT status, const char *step)
{
    if (FAILED(status))
        fail(step, status);
}

static ID3DBlob *compile(const char *source, const char *profile)
{
    ID3DBlob *blob = NULL, *errors = NULL;
    const HRESULT status = D3DCompile(source, strlen(source), NULL, NULL, NULL, "main",
        profile, 0, 0, &blob, &errors);
    if (errors) {
        if (FAILED(status))
            fputs((const char *)ID3D10Blob_GetBufferPointer(errors), stderr);
        ID3D10Blob_Release(errors);
    }
    check(status, profile);
    return blob;
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    struct demo *demo = (struct demo *)GetWindowLongPtrW(window, GWLP_USERDATA);
    (void)wparam;
    (void)lparam;
    if (message == WM_CLOSE && demo)
        demo->quit = true;
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static HWND create_window(struct demo *demo)
{
    const WNDCLASSW window_class = {
        .lpfnWndProc = window_proc,
        .hInstance = GetModuleHandleW(NULL),
        .lpszClassName = L"WineTongD3D11RenderDemo",
    };
    if (!RegisterClassW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        fail("register-window", HRESULT_FROM_WIN32(GetLastError()));
    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rect = {0, 0, (LONG)demo->width, (LONG)demo->height};
    AdjustWindowRect(&rect, style, FALSE);
    HWND window = CreateWindowW(window_class.lpszClassName, L"WineTong D3D11 render demo",
        style, (GetSystemMetrics(SM_CXSCREEN) - (rect.right - rect.left)) / 2,
        (GetSystemMetrics(SM_CYSCREEN) - (rect.bottom - rect.top)) / 2,
        rect.right - rect.left, rect.bottom - rect.top, NULL, NULL,
        window_class.hInstance, NULL);
    if (!window)
        fail("create-window", HRESULT_FROM_WIN32(GetLastError()));
    SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)demo);
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    return window;
}

static void create_device(struct demo *demo)
{
    const DXGI_SWAP_CHAIN_DESC swap_desc = {
        .BufferDesc = {
            .Width = demo->width,
            .Height = demo->height,
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .RefreshRate = {60, 1},
        },
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2,
        .OutputWindow = demo->window,
        .Windowed = TRUE,
        .SwapEffect = DXGI_SWAP_EFFECT_DISCARD,
    };
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL actual = 0;
    check(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
        levels, ARRAY_SIZE(levels), D3D11_SDK_VERSION, &swap_desc, &demo->swap_chain,
        &demo->device, &actual, &demo->context), "device");
    if (actual != D3D_FEATURE_LEVEL_11_0)
        fail("feature-level", E_FAIL);

    ID3D11Texture2D *back_buffer = NULL;
    check(IDXGISwapChain_GetBuffer(demo->swap_chain, 0, &IID_ID3D11Texture2D,
        (void **)&back_buffer), "backbuffer");
    check(ID3D11Device_CreateRenderTargetView(demo->device, (ID3D11Resource *)back_buffer,
        NULL, &demo->target), "render-target");
    ID3D11Texture2D_Release(back_buffer);

    const D3D11_BUFFER_DESC constants_desc = {
        .ByteWidth = sizeof(struct constants),
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
    };
    check(ID3D11Device_CreateBuffer(demo->device, &constants_desc, NULL,
        &demo->constants), "constant-buffer");

    const D3D11_RASTERIZER_DESC rasterizer_desc = {
        .FillMode = D3D11_FILL_SOLID,
        .CullMode = D3D11_CULL_NONE,
        .FrontCounterClockwise = FALSE,
        .DepthClipEnable = TRUE,
    };
    check(ID3D11Device_CreateRasterizerState(demo->device, &rasterizer_desc,
        &demo->rasterizer), "rasterizer");

    ID3DBlob *background_vs_blob = compile(background_source, "vs_5_0");
    ID3DBlob *background_ps_blob = compile(background_pixel_source, "ps_5_0");
    ID3DBlob *triangle_vs_blob = compile(triangle_source, "vs_5_0");
    ID3DBlob *triangle_ps_blob = compile(triangle_pixel_source, "ps_5_0");
    check(ID3D11Device_CreateVertexShader(demo->device,
        ID3D10Blob_GetBufferPointer(background_vs_blob),
        ID3D10Blob_GetBufferSize(background_vs_blob), NULL, &demo->background_vs),
        "background-vs");
    check(ID3D11Device_CreatePixelShader(demo->device,
        ID3D10Blob_GetBufferPointer(background_ps_blob),
        ID3D10Blob_GetBufferSize(background_ps_blob), NULL, &demo->background_ps),
        "background-ps");
    check(ID3D11Device_CreateVertexShader(demo->device,
        ID3D10Blob_GetBufferPointer(triangle_vs_blob),
        ID3D10Blob_GetBufferSize(triangle_vs_blob), NULL, &demo->triangle_vs),
        "triangle-vs");
    check(ID3D11Device_CreatePixelShader(demo->device,
        ID3D10Blob_GetBufferPointer(triangle_ps_blob),
        ID3D10Blob_GetBufferSize(triangle_ps_blob), NULL, &demo->triangle_ps),
        "triangle-ps");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    check(ID3D11Device_CreateInputLayout(demo->device, elements, ARRAY_SIZE(elements),
        ID3D10Blob_GetBufferPointer(triangle_vs_blob), ID3D10Blob_GetBufferSize(triangle_vs_blob),
        &demo->layout), "input-layout");
    ID3D10Blob_Release(background_vs_blob);
    ID3D10Blob_Release(background_ps_blob);
    ID3D10Blob_Release(triangle_vs_blob);
    ID3D10Blob_Release(triangle_ps_blob);

    const struct vertex triangle[] = {
        {{0.0f, 0.62f}, {1.0f, 0.25f, 0.2f}},
        {{0.54f, -0.38f}, {0.2f, 1.0f, 0.35f}},
        {{-0.54f, -0.38f}, {0.25f, 0.4f, 1.0f}},
    };
    const D3D11_BUFFER_DESC vertex_desc = {
        .ByteWidth = sizeof(triangle),
        .Usage = D3D11_USAGE_IMMUTABLE,
        .BindFlags = D3D11_BIND_VERTEX_BUFFER,
    };
    const D3D11_SUBRESOURCE_DATA vertex_data = {.pSysMem = triangle};
    check(ID3D11Device_CreateBuffer(demo->device, &vertex_desc, &vertex_data,
        &demo->vertices), "vertex-buffer");
}

static void render(struct demo *demo, float time)
{
    const float clear[4] = {0.01f, 0.01f, 0.03f, 1};
    ID3D11DeviceContext_ClearRenderTargetView(demo->context, demo->target, clear);

    struct constants constants = {
        .time = time,
        .aspect = (float)demo->width / (float)demo->height,
    };
    ID3D11DeviceContext_UpdateSubresource(demo->context, (ID3D11Resource *)demo->constants,
        0, NULL, &constants, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(demo->context, 1, &demo->target, NULL);
    const D3D11_VIEWPORT viewport = {
        .Width = (float)demo->width, .Height = (float)demo->height,
        .MinDepth = 0, .MaxDepth = 1,
    };
    ID3D11DeviceContext_RSSetViewports(demo->context, 1, &viewport);
    ID3D11DeviceContext_IASetPrimitiveTopology(demo->context,
        D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_RSSetState(demo->context, demo->rasterizer);
    ID3D11DeviceContext_VSSetConstantBuffers(demo->context, 0, 1, &demo->constants);
    ID3D11DeviceContext_PSSetConstantBuffers(demo->context, 0, 1, &demo->constants);

    ID3D11DeviceContext_IASetInputLayout(demo->context, NULL);
    ID3D11DeviceContext_VSSetShader(demo->context, demo->background_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(demo->context, demo->background_ps, NULL, 0);
    ID3D11DeviceContext_Draw(demo->context, 3, 0);

    const UINT stride = sizeof(struct vertex), offset = 0;
    ID3D11DeviceContext_IASetInputLayout(demo->context, demo->layout);
    ID3D11DeviceContext_IASetVertexBuffers(demo->context, 0, 1, &demo->vertices,
        &stride, &offset);
    ID3D11DeviceContext_VSSetShader(demo->context, demo->triangle_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(demo->context, demo->triangle_ps, NULL, 0);
    ID3D11DeviceContext_Draw(demo->context, 3, 0);

    IDXGISwapChain_Present(demo->swap_chain, 1, 0);
}

int main(int argc, char **argv)
{
    struct demo demo = {.width = 1000, .height = 700, .seconds = 120};
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            demo.seconds = (unsigned)strtoul(argv[++i], NULL, 10);
    }
    if (!demo.seconds)
        demo.seconds = 120;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WINETONG_D3D11_DEMO start seconds=%u size=%ux%u\n", demo.seconds,
        demo.width, demo.height);

    demo.window = create_window(&demo);
    create_device(&demo);
    printf("WINETONG_D3D11_DEMO device-ok\n");

    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    unsigned frames = 0;
    while (!demo.quit) {
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                demo.quit = true;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (demo.quit)
            break;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const float time = (float)(now.QuadPart - start.QuadPart) / (float)frequency.QuadPart;
        if (time >= (float)demo.seconds)
            break;
        render(&demo, time);
        ++frames;
    }
    printf("WINETONG_D3D11_DEMO done frames=%u\n", frames);
    IDXGISwapChain_Present(demo.swap_chain, 1, 0);
    return 0;
}
