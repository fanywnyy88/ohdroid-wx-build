/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>

static const char *volatile last_stage = "entry";

static void checkpoint(const char *stage, int frame)
{
    last_stage = stage;
    if (frame == 0) printf("WINETONG_D3D9_STAGE %s\n", stage);
}

static LONG CALLBACK record_access_violation(EXCEPTION_POINTERS *exception)
{
    const EXCEPTION_RECORD *record = exception->ExceptionRecord;
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
        fprintf(stderr, "WINETONG_D3D9_EXCEPTION stage=%s ip=%p address=%p access=%lu\n",
                last_stage, record->ExceptionAddress, (void *)record->ExceptionInformation[1],
                (unsigned long)record->ExceptionInformation[0]);
    return EXCEPTION_CONTINUE_SEARCH;
}

static void write_bc_block(unsigned char *data, D3DFORMAT format, unsigned int rgb565, int opaque)
{
    memset(data, 0, format == D3DFMT_DXT1 ? 8 : 16);
    if (format == D3DFMT_DXT2 || format == D3DFMT_DXT3) {
        memset(data, opaque ? 255 : 0, 8);
        data += 8;
    } else if (format == D3DFMT_DXT4 || format == D3DFMT_DXT5) {
        data[0] = opaque ? 255 : 0;
        data[1] = opaque ? 0 : 255;
        data += 8;
    }
    data[0] = (unsigned char)rgb565;
    data[1] = (unsigned char)(rgb565 >> 8);
}

static HRESULT upload_bc(IDirect3DTexture9 *texture, D3DFORMAT format, unsigned int level,
                         const RECT *region)
{
    static const unsigned int colors[] = { 0xf800, 0x07e0, 0x001f, 0xffff };
    D3DLOCKED_RECT blocks;
    HRESULT hr = IDirect3DTexture9_LockRect(texture, level, &blocks, region, 0);
    if (FAILED(hr)) return hr;

    if (level || region) {
        /* A mid-red mip distinguishes sRGB sampling from a linear view. */
        write_bc_block(blocks.pBits, format, level ? 0x8000 : 0xffe0, 1);
    } else {
        const int block_size = format == D3DFMT_DXT1 ? 8 : 16;
        for (int block = 0; block < 4; ++block) {
            unsigned char *data = (unsigned char *)blocks.pBits +
                (block / 2) * blocks.Pitch + (block % 2) * block_size;
            write_bc_block(data, format, colors[block], block != 3);
        }
    }
    return IDirect3DTexture9_UnlockRect(texture, level);
}

static HRESULT draw_bc_texture(IDirect3DDevice9 *device, IDirect3DTexture9 *texture,
                               int alpha, unsigned int mip, int srgb)
{
    static const struct { float x, y, z, rhw, u, v; } quad[] = {
        {  -0.5f,  -0.5f, 0.0f, 1.0f, 0.0f, 0.0f },
        { 319.5f,  -0.5f, 0.0f, 1.0f, 1.0f, 0.0f },
        {  -0.5f, 239.5f, 0.0f, 1.0f, 0.0f, 1.0f },
        { 319.5f, 239.5f, 0.0f, 1.0f, 1.0f, 1.0f }
    };
    HRESULT hr;
    if (FAILED(hr = IDirect3DDevice9_BeginScene(device))) return hr;
    if (SUCCEEDED(hr = IDirect3DDevice9_SetFVF(device, D3DFVF_XYZRHW | D3DFVF_TEX1)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetTexture(device, 0, (IDirect3DBaseTexture9 *)texture)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetTextureStageState(device, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetTextureStageState(device, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetSamplerState(device, 0, D3DSAMP_MIPFILTER, D3DTEXF_POINT)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetSamplerState(device, 0, D3DSAMP_MAXMIPLEVEL, mip)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetSamplerState(device, 0, D3DSAMP_SRGBTEXTURE, srgb)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetRenderState(device, D3DRS_ALPHABLENDENABLE, alpha)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetRenderState(device, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetRenderState(device, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA)) &&
        SUCCEEDED(hr = IDirect3DDevice9_SetRenderState(device, D3DRS_CULLMODE, D3DCULL_NONE)))
        hr = IDirect3DDevice9_DrawPrimitiveUP(device, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
    HRESULT end = IDirect3DDevice9_EndScene(device);
    return FAILED(hr) ? hr : end;
}

static int check_bc_texture(const D3DLOCKED_RECT *pixels, D3DFORMAT format, int frame,
                            unsigned int mip, int srgb, int updated)
{
    const int alpha = format != D3DFMT_DXT1;
    unsigned int expected[] = { 0xff0000, updated ? 0xffff00 : 0x00ff00, 0x0000ff, alpha ? 0 : 0xffffff };
    unsigned int actual[4];
    int missed = 0;

    for (int block = 0; block < 4; ++block) {
        const unsigned char *row = (const unsigned char *)pixels->pBits +
            (60 + 120 * (block / 2)) * pixels->Pitch;
        actual[block] = ((const unsigned int *)row)[80 + 160 * (block % 2)] & 0xffffffu;
        if (mip) {
            /* UNORM 16/31 expands to about 132. Its sRGB decode is about 59. */
            const unsigned int red = actual[block] >> 16;
            missed += (actual[block] & 0xffffu) != 0 ||
                red < (srgb ? 57u : 130u) || red > (srgb ? 61u : 134u);
        } else {
            missed += actual[block] != expected[block];
        }
    }
    if (frame < 20 || missed)
        printf("WINETONG_D3D9_BC format=DXT%c frame=%d mip=%u srgb=%d updated=%d pixels=%06x,%06x,%06x,%06x missing=%d\n",
               (char)(format >> 24), frame, mip, srgb, updated, actual[0], actual[1], actual[2], actual[3], missed);
    return missed;
}

static HRESULT upload_bc_resource(IDirect3DTexture9 *texture, D3DFORMAT format)
{
    const D3DFORMAT ati1 = (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1');
    const D3DFORMAT ati2 = (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2');
    const unsigned char red[] = { 255, 64, 192, 0 };
    const unsigned char green[] = { 0, 255, 64, 192 };
    const unsigned int colors[] = { 0xf800, 0x07e0, 0x001f, 0xffff };
    const unsigned int block_size = format == ati1 ? 8 : 16;
    D3DLOCKED_RECT locked;
    HRESULT hr = IDirect3DTexture9_LockRect(texture, 0, &locked, NULL, 0);
    if (FAILED(hr)) return hr;

    /* DXVK exposes the legacy ATI1/ATI2 logical pitch. The compressed 16-wide
     * payload still holds four real blocks per row. */
    const unsigned int pitch = format == ati1 || format == ati2 ? 4 * block_size : (unsigned int)locked.Pitch;

    for (unsigned int y = 0; y < 2; ++y) {
        for (unsigned int x = 0; x < 4; ++x) {
            unsigned int block = 2 * y + x / 2;
            unsigned char *data = (unsigned char *)locked.pBits + y * pitch + x * block_size;
            if (format == ati1 || format == ati2) {
                memset(data, 0, block_size);
                data[0] = red[block];
                if (format == ati2) data[8] = green[block];
            } else {
                write_bc_block(data, format, colors[block], 1);
            }
        }
    }
    return IDirect3DTexture9_UnlockRect(texture, 0);
}

static HRESULT draw_bc_resource(IDirect3DDevice9 *device, D3DFORMAT format, int partial)
{
    IDirect3DTexture9 *source = NULL, *destination = NULL;
    IDirect3DSurface9 *source_level = NULL, *destination_level = NULL;
    const RECT update = { 8, 0, 16, 4 };
    const POINT point = { 8, 0 };
    D3DLOCKED_RECT locked;
    HRESULT hr;

    if (FAILED(hr = IDirect3DDevice9_CreateTexture(device, 16, 8, 1, 0,
                    format, D3DPOOL_SYSTEMMEM, &source, NULL))) goto done;
    if (FAILED(hr = IDirect3DDevice9_CreateTexture(device, 16, 8, 1, 0,
                    format, D3DPOOL_DEFAULT, &destination, NULL))) goto done;
    if (FAILED(hr = upload_bc_resource(source, format))) goto done;
    if (FAILED(hr = IDirect3DDevice9_UpdateTexture(device, (IDirect3DBaseTexture9 *)source,
                    (IDirect3DBaseTexture9 *)destination))) goto done;
    if (partial) {
        if (FAILED(hr = IDirect3DTexture9_LockRect(source, 0, &locked, &update, 0))) goto done;
        write_bc_block(locked.pBits, format, 0xffe0, 1);
        write_bc_block((unsigned char *)locked.pBits + 16, format, 0xffe0, 1);
        if (FAILED(hr = IDirect3DTexture9_UnlockRect(source, 0))) goto done;
        if (FAILED(hr = IDirect3DTexture9_GetSurfaceLevel(source, 0, &source_level))) goto done;
        if (FAILED(hr = IDirect3DTexture9_GetSurfaceLevel(destination, 0, &destination_level))) goto done;
        if (FAILED(hr = IDirect3DDevice9_UpdateSurface(device, source_level, &update,
                        destination_level, &point))) goto done;
    }
    hr = draw_bc_texture(device, destination, 0, 0, 0);
done:
    if (destination_level) IDirect3DSurface9_Release(destination_level);
    if (source_level) IDirect3DSurface9_Release(source_level);
    if (destination) IDirect3DTexture9_Release(destination);
    if (source) IDirect3DTexture9_Release(source);
    return hr;
}

static int check_bc_resource(const D3DLOCKED_RECT *pixels, int frame)
{
    static const unsigned int expected[][4] = {
        { 0xff0000, 0x400000, 0xc00000, 0x000000 },
        { 0x00ffff, 0xff40ff, 0x40c0ff, 0xc000ff },
        { 0xff0000, 0xffff00, 0x0000ff, 0xffffff },
    };
    int missed = 0;
    unsigned int actual[4];
    for (int i = 0; i < 4; ++i) {
        const unsigned char *row = (const unsigned char *)pixels->pBits +
            (60 + 120 * (i / 2)) * pixels->Pitch;
        actual[i] = ((const unsigned int *)row)[80 + 160 * (i % 2)] & 0xffffffu;
        missed += actual[i] != expected[frame][i];
    }
    printf("WINETONG_D3D9_BC_RESOURCE case=%d pixels=%06x,%06x,%06x,%06x missing=%d\n",
           frame, actual[0], actual[1], actual[2], actual[3], missed);
    return missed;
}

static HRESULT stretch_rgba4(IDirect3DDevice9 *device, int *missed)
{
    IDirect3DTexture9 *upload = NULL, *texture = NULL;
    IDirect3DSurface9 *source = NULL, *target = NULL, *copy = NULL;
    const RECT src_rect = {1, 0, 3, 2};
    const RECT dst_rect = {0, 0, 1, 2};
    const D3DTEXTUREFILTERTYPE filters[] = {D3DTEXF_POINT, D3DTEXF_LINEAR};
    const DWORD expected[][2] = {{0x55aacc11, 0xdd224499}, {0x99668855, 0xdd224499}};
    D3DLOCKED_RECT pixels;
    HRESULT hr;

    checkpoint("CreateRGBA4Textures", 0);
    if (FAILED(hr = IDirect3DDevice9_CreateTexture(device, 4, 2, 1, 0, D3DFMT_A4R4G4B4,
                    D3DPOOL_SYSTEMMEM, &upload, NULL))) goto done;
    if (FAILED(hr = IDirect3DDevice9_CreateTexture(device, 4, 2, 1, 0, D3DFMT_A4R4G4B4,
                    D3DPOOL_DEFAULT, &texture, NULL))) goto done;
    checkpoint("UploadRGBA4Texture", 0);
    if (FAILED(hr = IDirect3DTexture9_LockRect(upload, 0, &pixels, NULL, 0))) goto done;
    for (int y = 0; y < 2; ++y) {
        unsigned short *row = (unsigned short *)((unsigned char *)pixels.pBits + y * pixels.Pitch);
        for (int x = 0; x < 4; ++x)
            row[x] = x % 2 ? 0x5ac1 : 0xd249;
    }
    if (FAILED(hr = IDirect3DTexture9_UnlockRect(upload, 0))) goto done;
    if (FAILED(hr = IDirect3DDevice9_UpdateTexture(device, (IDirect3DBaseTexture9 *)upload,
                    (IDirect3DBaseTexture9 *)texture))) goto done;
    if (FAILED(hr = IDirect3DTexture9_GetSurfaceLevel(texture, 0, &source))) goto done;
    checkpoint("CreateRGBA8Targets", 0);
    if (FAILED(hr = IDirect3DDevice9_CreateRenderTarget(device, 2, 2, D3DFMT_A8R8G8B8,
                    D3DMULTISAMPLE_NONE, 0, FALSE, &target, NULL))) goto done;
    if (FAILED(hr = IDirect3DDevice9_CreateOffscreenPlainSurface(device, 2, 2, D3DFMT_A8R8G8B8,
                    D3DPOOL_SYSTEMMEM, &copy, NULL))) goto done;

    for (unsigned i = 0; i < sizeof(filters) / sizeof(filters[0]); ++i) {
        checkpoint(i ? "StretchRectLinear" : "StretchRectPoint", 0);
        if (FAILED(hr = IDirect3DDevice9_StretchRect(device, source, &src_rect, target,
                        i ? &dst_rect : NULL, filters[i]))) goto done;
        if (FAILED(hr = IDirect3DDevice9_GetRenderTargetData(device, target, copy))) goto done;
        if (FAILED(hr = IDirect3DSurface9_LockRect(copy, &pixels, NULL, D3DLOCK_READONLY))) goto done;
        for (int y = 0; y < 2; ++y) {
            const DWORD *row = (const DWORD *)((const unsigned char *)pixels.pBits + y * pixels.Pitch);
            *missed += (row[0] != expected[i][0]) + (row[1] != expected[i][1]);
            printf("WINETONG_D3D9_RGBA4_STRETCH bits=%zu filter=%s row=%d actual=%08lx,%08lx expected=%08lx,%08lx\n",
                   8 * sizeof(void *), i ? "linear" : "point", y, (unsigned long)row[0], (unsigned long)row[1],
                   (unsigned long)expected[i][0], (unsigned long)expected[i][1]);
        }
        if (FAILED(hr = IDirect3DSurface9_UnlockRect(copy))) goto done;
    }
done:
    if (copy) IDirect3DSurface9_Release(copy);
    if (target) IDirect3DSurface9_Release(target);
    if (source) IDirect3DSurface9_Release(source);
    if (texture) IDirect3DTexture9_Release(texture);
    if (upload) IDirect3DTexture9_Release(upload);
    return hr;
}

int main(int argc, char **argv)
{
    static const char class_name[] = "WineTong D3D9 probe";
    const D3DCOLOR color = 0xff4488aau;
    WNDCLASSA wc = { .lpfnWndProc = DefWindowProcA, .hInstance = GetModuleHandleA(NULL),
                     .lpszClassName = class_name };
    D3DPRESENT_PARAMETERS config = {
        .BackBufferWidth = 320, .BackBufferHeight = 240, .BackBufferFormat = D3DFMT_X8R8G8B8,
        .BackBufferCount = 1, .SwapEffect = D3DSWAPEFFECT_DISCARD,
        .Windowed = TRUE, .PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE
    };
    IDirect3D9 *d3d = NULL;
    IDirect3DDevice9 *device = NULL;
    IDirect3DSurface9 *target = NULL, *copy = NULL;
    const D3DFORMAT formats[] = { D3DFMT_DXT1, D3DFMT_DXT2, D3DFMT_DXT3, D3DFMT_DXT4, D3DFMT_DXT5 };
    const D3DFORMAT resource_formats[] = { (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'),
        (D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2'), D3DFMT_DXT5 };
    IDirect3DTexture9 *textures[5] = { NULL };
    D3DLOCKED_RECT pixels;
    D3DADAPTER_IDENTIFIER9 adapter;
    HWND window = NULL;
    HRESULT hr = E_FAIL;
    const int present_only = argc == 2 && !strcmp(argv[1], "present");
    const int readback_only = argc == 2 && !strcmp(argv[1], "readback");
    const int bc_matrix = argc == 2 && !strcmp(argv[1], "bc-matrix");
    const int bc_resources = argc == 2 && !strcmp(argv[1], "bc-resources");
    const int rgba4_stretch = argc == 2 && !strcmp(argv[1], "rgba4-stretch");
    const int bc = bc_matrix || (argc == 2 && !strcmp(argv[1], "bc"));
    const char *mode = bc_resources ? "bc-resources" : bc_matrix ? "bc-matrix" : bc ? "bc" :
        present_only ? "present" : readback_only ? "readback" : rgba4_stretch ? "rgba4-stretch" : "both";
    unsigned int pixel = 0;
    int frame = 0, missed = 0, result = 1;

    setvbuf(stdout, NULL, _IONBF, 0);
    AddVectoredExceptionHandler(1, record_access_violation);
    checkpoint("window", 0);
    if (!RegisterClassA(&wc)) goto done;
    window = CreateWindowA(class_name, class_name, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                           CW_USEDEFAULT, CW_USEDEFAULT, 336, 280, NULL, NULL, wc.hInstance, NULL);
    if (!window) goto done;
    config.hDeviceWindow = window;
    checkpoint("Direct3DCreate9", 0);
    d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) goto done;
    checkpoint("CreateDevice", 0);
    hr = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                 bc || bc_resources || rgba4_stretch ? D3DCREATE_HARDWARE_VERTEXPROCESSING :
                                     D3DCREATE_SOFTWARE_VERTEXPROCESSING,
                                 &config, &device);
    if (FAILED(hr)) goto done;
    checkpoint("GetAdapterIdentifier", 0);
    if (SUCCEEDED(IDirect3D9_GetAdapterIdentifier(d3d, D3DADAPTER_DEFAULT, 0, &adapter)))
        printf("WINETONG_D3D9_DEVICE bits=%zu name=%s\n", 8 * sizeof(void *), adapter.Description);
    if (rgba4_stretch) {
        hr = stretch_rgba4(device, &missed);
        result = FAILED(hr) || missed != 0;
        goto done;
    }
    if (!present_only) {
        checkpoint("GetRenderTarget", 0);
        if (FAILED(hr = IDirect3DDevice9_GetRenderTarget(device, 0, &target))) goto done;
        checkpoint("CreateOffscreenPlainSurface", 0);
        if (FAILED(hr = IDirect3DDevice9_CreateOffscreenPlainSurface(device, 320, 240,
                        D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, NULL))) goto done;
    }
    const ULONGLONG start = GetTickCount64();
    for (frame = 0; frame < (bc_resources ? 3 : bc_matrix ? 120 : 12); ++frame) {
        MSG message;
        const int index = bc_matrix ? (frame < 20 ? frame / 4 : frame % 5) : 4 * (frame % 2);
        const int phase = bc_matrix && frame < 20 ? frame % 4 : 3;
        const unsigned int mip = bc_matrix && (phase == 1 || phase == 2);
        const int srgb = bc_matrix && phase == 2;
        const int updated = bc_matrix && phase == 3;
        while (PeekMessageA(&message, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&message);
        checkpoint("Clear", frame);
        if (FAILED(hr = IDirect3DDevice9_Clear(device, 0, NULL, D3DCLEAR_TARGET,
                        bc || bc_resources ? 0xff000000u : color, 1.0f, 0))) goto done;
        if (bc_resources) {
            checkpoint("DrawBCResource", 0);
            if (FAILED(hr = draw_bc_resource(device, resource_formats[frame], frame == 2))) goto done;
        } else if (bc) {
            if (!textures[index]) {
                checkpoint("CreateBCTexture", frame);
                if (FAILED(hr = IDirect3DDevice9_CreateTexture(device, 8, 8, bc_matrix ? 2 : 1, 0,
                            formats[index], D3DPOOL_MANAGED, &textures[index], NULL))) goto done;
                checkpoint("UploadBCTexture", frame);
                if (FAILED(hr = upload_bc(textures[index], formats[index], 0, NULL))) goto done;
                if (bc_matrix && FAILED(hr = upload_bc(textures[index], formats[index], 1, NULL))) goto done;
            }
            if (updated && frame < 20) {
                RECT update = { 4, 0, 8, 4 };
                checkpoint("UpdateBCTexture", frame);
                if (FAILED(hr = upload_bc(textures[index], formats[index], 0, &update))) goto done;
            }
            checkpoint("DrawBCTexture", frame);
            if (FAILED(hr = draw_bc_texture(device, textures[index], index != 0, mip, srgb))) goto done;
        }
        if (!present_only) {
            checkpoint("GetRenderTargetData", frame);
            if (FAILED(hr = IDirect3DDevice9_GetRenderTargetData(device, target, copy))) goto done;
            checkpoint("LockRect", frame);
            if (FAILED(hr = IDirect3DSurface9_LockRect(copy, &pixels, NULL, D3DLOCK_READONLY))) goto done;
            if (bc_resources) {
                missed += check_bc_resource(&pixels, frame);
            } else if (bc) {
                missed += check_bc_texture(&pixels, formats[index], frame, mip, srgb, updated);
            } else {
                pixel = *(unsigned int *)pixels.pBits & 0xffffffu;
                if (pixel != (color & 0xffffffu)) ++missed;
            }
            IDirect3DSurface9_UnlockRect(copy);
        }
        if (!readback_only) {
            checkpoint("Present", frame);
            if (FAILED(hr = IDirect3DDevice9_Present(device, NULL, NULL, NULL, NULL))) goto done;
        }
        if (!bc_matrix) Sleep(40);
    }
    if (bc_matrix) printf("WINETONG_D3D9_TIMING frames=%d milliseconds=%llu\n", frame, GetTickCount64() - start);
    checkpoint("complete", frame);
    result = missed != 0;
    if (present_only) {
        printf("WINETONG_D3D9_VISIBLE bits=%zu color=%06lx\n", 8 * sizeof(void *),
               (unsigned long)color & 0xfffffful);
        Sleep(5000);
    }
done:
    printf("WINETONG_D3D9_RESULT bits=%zu status=%d frames=%d step=%s hr=%08lx pixel=%06x mode=%s missing=%d\n",
           8 * sizeof(void *), result, frame, last_stage, (unsigned long)hr, pixel, mode, missed);
    if (copy) IDirect3DSurface9_Release(copy);
    if (target) IDirect3DSurface9_Release(target);
    for (size_t i = 0; i < sizeof(textures) / sizeof(textures[0]); ++i)
        if (textures[i]) IDirect3DTexture9_Release(textures[i]);
    if (device) IDirect3DDevice9_Release(device);
    if (d3d) IDirect3D9_Release(d3d);
    if (window) DestroyWindow(window);
    return result;
}
