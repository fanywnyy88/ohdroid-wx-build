/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const struct phase {
    const char *name;
    UINT width, height;
    BOOL fullscreen;
    uint32_t rgb;
} phases[] = {
    { "window", 640, 400, FALSE, 0x3279ab },
    { "resized", 800, 480, FALSE, 0xa25423 },
    { "fullscreen", 1024, 768, TRUE, 0x268c53 },
    { "restored", 640, 400, FALSE, 0x7350a4 },
};

enum { PHASE_MS = 8000, MIN_PRESENTS = 30 };
static const DWORD window_style = WS_OVERLAPPEDWINDOW;
static const UINT dxgi_flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;

static void write_record(DWORD stream, const char *format, ...)
{
    char record[160];
    va_list args;
    va_start(args, format);
    const int size = vsnprintf(record, sizeof(record), format, args);
    va_end(args);

    /* Write each marker in one operation so Wine's console output reaches
     * the host log as a record even while the compositor is logging.
     */
    DWORD written;
    if (size < 0 || (size_t)size >= sizeof(record) ||
        !WriteFile(GetStdHandle(stream), record, (DWORD)size, &written, NULL) || written != (DWORD)size)
        exit(1);
}

static void check(HRESULT hr, const char *step)
{
    if (FAILED(hr)) {
        write_record(STD_ERROR_HANDLE, "WINETONG_SWAPCHAIN_ERROR step=%s hr=%08lx\r\n", step, (unsigned long)hr);
        exit(1);
    }
}

static void require(int condition, const char *step)
{
    if (!condition)
        check(E_FAIL, step);
}

static void resize_window(HWND wnd, const struct phase *p)
{
    RECT rect = {0, 0, p->width, p->height};
    require(AdjustWindowRect(&rect, window_style, FALSE), "adjust-window");
    require(SetWindowPos(wnd, NULL, 80, 80, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOZORDER | SWP_NOACTIVATE), "resize-window");
}

static LRESULT CALLBACK window_proc(HWND wnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_DESTROY)
        PostQuitMessage(0);
    return DefWindowProcW(wnd, message, wparam, lparam);
}

static void pump(void)
{
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        require(m.message != WM_QUIT, "premature-close");
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

static void check_pixel(const struct phase *p, uint32_t rgb)
{
    write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_PIXEL phase=%s actual=%06lx expected=%06lx\r\n",
                 p->name, (unsigned long)rgb, (unsigned long)p->rgb);
    require(rgb == p->rgb, "backbuffer-pixel");
}

static void phase_start(const struct phase *p, UINT width, UINT height, BOOL fullscreen)
{
    write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_PHASE phase=%s extent=%ux%u fullscreen=%u\r\n",
                 p->name, width, height, (unsigned)!!fullscreen);
    require(width == p->width && height == p->height && !!fullscreen == !!p->fullscreen,
            "swapchain-state");
}

static void phase_done(const struct phase *p, unsigned frames, ULONGLONG elapsed)
{
    write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_PHASE_DONE phase=%s frames=%u elapsed_ms=%llu\r\n",
                 p->name, frames, (unsigned long long)elapsed);
    require(frames >= MIN_PRESENTS, "too-few-presents");
}

static void d3d9_cycle(HWND wnd)
{
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    IDirect3DDevice9 *dev = NULL;
    require(d3d != NULL, "Direct3DCreate9");
    for (unsigned i = 0; i < sizeof(phases) / sizeof(phases[0]); i++) {
        const struct phase *p = &phases[i];
        D3DPRESENT_PARAMETERS params = {
            .BackBufferWidth = p->width, .BackBufferHeight = p->height,
            .BackBufferFormat = D3DFMT_X8R8G8B8, .BackBufferCount = 1,
            .SwapEffect = D3DSWAPEFFECT_DISCARD, .hDeviceWindow = wnd,
            .Windowed = !p->fullscreen, .PresentationInterval = D3DPRESENT_INTERVAL_ONE,
        };
        if (i == 0) {
            const HRESULT hr = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, wnd,
                D3DCREATE_HARDWARE_VERTEXPROCESSING, &params, &dev);
            check(hr, "d3d9-create");
            write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_DEVICE mode=hal hr=%08lx\r\n", (unsigned long)hr);
        } else {
            check(IDirect3DDevice9_Reset(dev, &params), "d3d9-reset");
        }
        if (!p->fullscreen)
            resize_window(wnd, p);
        IDirect3DSurface9 *back, *readback;
        IDirect3DSwapChain9 *swap;
        D3DSURFACE_DESC desc;
        check(IDirect3DDevice9_GetSwapChain(dev, 0, &swap), "d3d9-get-swapchain");
        check(IDirect3DSwapChain9_GetPresentParameters(swap, &params), "d3d9-mode");
        IDirect3DSwapChain9_Release(swap);
        check(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back), "d3d9-backbuffer");
        check(IDirect3DSurface9_GetDesc(back, &desc), "d3d9-desc");
        phase_start(p, desc.Width, desc.Height, !params.Windowed);
        check(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, desc.Width, desc.Height, desc.Format,
               D3DPOOL_SYSTEMMEM, &readback, NULL), "d3d9-staging");
        const ULONGLONG start = GetTickCount64();
        unsigned frames = 0;
        do {
            pump();
            uint32_t pixel = 0;
            check(IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET,
                                       0xff000000u | p->rgb, 1.0f, 0), "d3d9-clear");
            if (!frames) {
                D3DLOCKED_RECT map;
                check(IDirect3DDevice9_GetRenderTargetData(dev, back, readback), "d3d9-copy");
                check(IDirect3DSurface9_LockRect(readback, &map, NULL, D3DLOCK_READONLY), "d3d9-lock");
                const unsigned char *last_row = (const unsigned char *)map.pBits + (p->height - 1) * map.Pitch;
                pixel = ((const uint32_t *)last_row)[p->width - 1] & 0xffffff;
                check(IDirect3DSurface9_UnlockRect(readback), "d3d9-unlock");
            }
            check(IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL), "d3d9-present");
            if (!frames)
                check_pixel(p, pixel);
            frames++;
            Sleep(16);
        } while (GetTickCount64() - start < PHASE_MS);
        IDirect3DSurface9_Release(readback);
        IDirect3DSurface9_Release(back);
        phase_done(p, frames, GetTickCount64() - start);
    }
    IDirect3DDevice9_Release(dev);
    IDirect3D9_Release(d3d);
}

static uint32_t rgba_rgb(const void *data)
{
    const unsigned char *bytes = data;
    return ((uint32_t)bytes[0] << 16) | ((uint32_t)bytes[1] << 8) | bytes[2];
}

static void dxgi_cycle(HWND wnd, D3D_FEATURE_LEVEL level)
{
    typedef HRESULT (WINAPI *create_d3d10_swapchain)(IDXGIAdapter *, D3D10_DRIVER_TYPE,
        HMODULE, UINT, D3D10_FEATURE_LEVEL1, UINT, DXGI_SWAP_CHAIN_DESC *,
        IDXGISwapChain **, ID3D10Device1 **);
    IDXGISwapChain *swap = NULL;
    ID3D10Device1 *dev10 = NULL;
    ID3D11Device *dev11 = NULL;
    ID3D11DeviceContext *ctx = NULL;
    HMODULE d3d10 = NULL;
    DXGI_SWAP_CHAIN_DESC config = {
        .BufferDesc = { .Width = phases[0].width, .Height = phases[0].height,
                        .Format = DXGI_FORMAT_R8G8B8A8_UNORM },
        .SampleDesc = { 1, 0 }, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2, .OutputWindow = wnd, .Windowed = TRUE,
        .SwapEffect = DXGI_SWAP_EFFECT_DISCARD, .Flags = dxgi_flags,
    };
    if (level == D3D_FEATURE_LEVEL_11_0) {
        D3D_FEATURE_LEVEL actual;
        const HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
            &level, 1, D3D11_SDK_VERSION, &config, &swap, &dev11, &actual, &ctx);
        check(hr, "d3d11-create");
        write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_DEVICE requested=%x actual=%x hr=%08lx\r\n",
            (unsigned)level, (unsigned)actual, (unsigned long)hr);
        require(actual == level, "d3d11-level");
    } else {
        d3d10 = LoadLibraryW(L"d3d10_1.dll");
        require(d3d10 != NULL, "load-d3d10");
        create_d3d10_swapchain create =
            (create_d3d10_swapchain)GetProcAddress(d3d10, "D3D10CreateDeviceAndSwapChain1");
        require(create != NULL, "load-d3d10-create");
        const HRESULT hr = create(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0,
            (D3D10_FEATURE_LEVEL1)level, D3D10_1_SDK_VERSION, &config, &swap, &dev10);
        check(hr, "d3d10-create");
        const D3D_FEATURE_LEVEL actual = (D3D_FEATURE_LEVEL)ID3D10Device1_GetFeatureLevel(dev10);
        write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_DEVICE requested=%x actual=%x hr=%08lx\r\n",
            (unsigned)level, (unsigned)actual, (unsigned long)hr);
        require(actual == level, "d3d10-level");
    }
    for (unsigned i = 0; i < sizeof(phases) / sizeof(phases[0]); i++) {
        const struct phase *p = &phases[i];
        if (i != 0) {
            if (p->fullscreen) {
                const DXGI_MODE_DESC mode = {
                    .Width = p->width, .Height = p->height, .Format = config.BufferDesc.Format,
                };
                check(IDXGISwapChain_ResizeTarget(swap, &mode), "dxgi-resize-target");
                require(IDXGISwapChain_SetFullscreenState(swap, TRUE, NULL) == S_OK, "dxgi-enter-fullscreen");
            } else {
                if (phases[i - 1].fullscreen)
                    require(IDXGISwapChain_SetFullscreenState(swap, FALSE, NULL) == S_OK, "dxgi-leave-fullscreen");
                resize_window(wnd, p);
            }
            check(IDXGISwapChain_ResizeBuffers(swap, 0, p->width, p->height, DXGI_FORMAT_UNKNOWN, dxgi_flags),
                  "dxgi-resize-buffers");
        }
        BOOL fullscreen;
        check(IDXGISwapChain_GetFullscreenState(swap, &fullscreen, NULL), "dxgi-mode");
        ID3D10Texture2D *back10 = NULL, *read10 = NULL;
        ID3D11Texture2D *back11 = NULL, *read11 = NULL;
        ID3D10RenderTargetView *view10 = NULL;
        ID3D11RenderTargetView *view11 = NULL;
        if (dev10) {
            const D3D10_TEXTURE2D_DESC staging = {
                .Width = 1, .Height = 1, .MipLevels = 1, .ArraySize = 1, .Format = config.BufferDesc.Format,
                .SampleDesc = {1, 0}, .Usage = D3D10_USAGE_STAGING, .CPUAccessFlags = D3D10_CPU_ACCESS_READ,
            };
            check(IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D10Texture2D, (void **)&back10), "d3d10-backbuffer");
            D3D10_TEXTURE2D_DESC actual;
            ID3D10Texture2D_GetDesc(back10, &actual);
            phase_start(p, actual.Width, actual.Height, fullscreen);
            check(ID3D10Device1_CreateRenderTargetView(dev10, (ID3D10Resource *)back10, NULL, &view10), "d3d10-view");
            check(ID3D10Device1_CreateTexture2D(dev10, &staging, NULL, &read10), "d3d10-staging");
        } else {
            const D3D11_TEXTURE2D_DESC staging = {
                .Width = 1, .Height = 1, .MipLevels = 1, .ArraySize = 1, .Format = config.BufferDesc.Format,
                .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
            };
            check(IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&back11), "d3d11-backbuffer");
            D3D11_TEXTURE2D_DESC actual;
            ID3D11Texture2D_GetDesc(back11, &actual);
            phase_start(p, actual.Width, actual.Height, fullscreen);
            check(ID3D11Device_CreateRenderTargetView(dev11, (ID3D11Resource *)back11, NULL, &view11), "d3d11-view");
            check(ID3D11Device_CreateTexture2D(dev11, &staging, NULL, &read11), "d3d11-staging");
        }
        const float color[4] = {
            ((p->rgb >> 16) & 255) / 255.0f, ((p->rgb >> 8) & 255) / 255.0f, (p->rgb & 255) / 255.0f, 1.0f,
        };
        const ULONGLONG start = GetTickCount64();
        unsigned frames = 0;
        int sampled = 0;
        uint32_t pixel = 0;
        do {
            pump();
            if (dev10) {
                ID3D10Device1_ClearRenderTargetView(dev10, view10, color);
                if (!sampled) {
                    const D3D10_BOX box = {p->width - 1, p->height - 1, 0, p->width, p->height, 1};
                    D3D10_MAPPED_TEXTURE2D map;
                    ID3D10Device1_CopySubresourceRegion(dev10, (ID3D10Resource *)read10, 0, 0, 0, 0,
                                                      (ID3D10Resource *)back10, 0, &box);
                    check(ID3D10Texture2D_Map(read10, 0, D3D10_MAP_READ, 0, &map), "d3d10-map");
                    pixel = rgba_rgb(map.pData);
                    ID3D10Texture2D_Unmap(read10, 0);
                }
            } else {
                ID3D11DeviceContext_ClearRenderTargetView(ctx, view11, color);
                if (!sampled) {
                    const D3D11_BOX box = {p->width - 1, p->height - 1, 0, p->width, p->height, 1};
                    D3D11_MAPPED_SUBRESOURCE map;
                    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)read11, 0, 0, 0, 0,
                                                             (ID3D11Resource *)back11, 0, &box);
                    check(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)read11, 0, D3D11_MAP_READ, 0, &map), "d3d11-map");
                    pixel = rgba_rgb(map.pData);
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)read11, 0);
                }
            }
            sampled = 1;
            const HRESULT hr = IDXGISwapChain_Present(swap, 1, 0);
            check(hr, "dxgi-present");
            if (hr == S_OK && !frames)
                check_pixel(p, pixel);
            frames += hr == S_OK;
            Sleep(16);
        } while (GetTickCount64() - start < PHASE_MS);
        if (dev10) {
            ID3D10Texture2D_Release(read10);
            ID3D10RenderTargetView_Release(view10);
            ID3D10Texture2D_Release(back10);
        } else {
            ID3D11Texture2D_Release(read11);
            ID3D11RenderTargetView_Release(view11);
            ID3D11Texture2D_Release(back11);
        }
        phase_done(p, frames, GetTickCount64() - start);
    }
    IDXGISwapChain_Release(swap);
    if (dev10) {
        ID3D10Device1_Release(dev10);
        FreeLibrary(d3d10);
    } else {
        ID3D11DeviceContext_Release(ctx);
        ID3D11Device_Release(dev11);
    }
}

int main(int argc, char **argv)
{
    require(argc == 2, "usage-d3d9-d3d10.0-d3d10.1-d3d11.0");
    D3D_FEATURE_LEVEL level = 0;
    if (!strcmp(argv[1], "d3d10.0"))
        level = D3D_FEATURE_LEVEL_10_0;
    else if (!strcmp(argv[1], "d3d10.1"))
        level = D3D_FEATURE_LEVEL_10_1;
    else if (!strcmp(argv[1], "d3d11.0"))
        level = D3D_FEATURE_LEVEL_11_0;
    else
        require(!strcmp(argv[1], "d3d9"), "renderer");
    write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_START api=%s bits=%zu\r\n", argv[1], 8 * sizeof(void *));
    const WNDCLASSW cls = {
        .lpfnWndProc = window_proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"WineTongSwapchainProbe",
    };
    require(RegisterClassW(&cls) != 0, "register-window");
    HWND wnd = CreateWindowW(cls.lpszClassName, L"WineTong swapchain cycle", window_style, 0, 0, 640, 400,
                             NULL, NULL, cls.hInstance, NULL);
    require(wnd != NULL, "create-window");
    resize_window(wnd, &phases[0]);
    ShowWindow(wnd, SW_SHOW);
    if (level)
        dxgi_cycle(wnd, level);
    else
        d3d9_cycle(wnd);
    DestroyWindow(wnd);
    write_record(STD_OUTPUT_HANDLE, "WINETONG_SWAPCHAIN_RESULT api=%s bits=%zu status=0\r\n",
                 argv[1], 8 * sizeof(void *));
    return 0;
}
