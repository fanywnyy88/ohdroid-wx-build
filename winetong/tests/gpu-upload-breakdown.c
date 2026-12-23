// SPDX-License-Identifier: GPL-2.0-or-later
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { Warmup = 3, Samples = 24, Runs = 3 };

static FILE *output;
static LONGLONG frequency;
static ID3D11Device *device;
static ID3D11DeviceContext *immediate, *deferred;
static ID3D11Query *event;
static void *(*volatile copy_bytes)(void *, const void *, size_t) = memcpy;

struct stamp {
    LONGLONG ticks;
    uint64_t cpu_100ns;
};

struct texture_pair {
    ID3D11Texture2D *image;
    ID3D11Texture2D *staging;
    unsigned width, height;
    unsigned run;
};

static void check(HRESULT result, const char *step)
{
    if (FAILED(result)) {
        fprintf(output, "error\t%s\t%08lx\n", step, (unsigned long)result);
        fflush(output);
        exit(EXIT_FAILURE);
    }
}

static uint64_t filetime(FILETIME value)
{
    return (uint64_t)value.dwHighDateTime << 32 | value.dwLowDateTime;
}

static struct stamp now(bool start)
{
    FILETIME created, exited, kernel, user;
    LARGE_INTEGER ticks;
    if (!start)
        QueryPerformanceCounter(&ticks);
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
        check(HRESULT_FROM_WIN32(GetLastError()), "GetThreadTimes");
    if (start)
        QueryPerformanceCounter(&ticks);
    return (struct stamp){ticks.QuadPart, filetime(kernel) + filetime(user)};
}

static void row(const struct texture_pair *texture, const char *mode, const char *stage,
    unsigned sample, struct stamp start, struct stamp stop)
{
    if (sample < Warmup)
        return;
    const LONGLONG elapsed_us = (stop.ticks - start.ticks) * 1000000 / frequency;
    const uint64_t cpu_us = (stop.cpu_100ns - start.cpu_100ns) / 10;
    fprintf(output, "%u\t%u\t%u\t%s\t%s\t%u\t%lld\t%llu\n",
        texture->run, texture->width, texture->height, mode, stage, sample - Warmup,
        (long long)elapsed_us, (unsigned long long)cpu_us);
}

static void wait_event(void)
{
    const ULONGLONG deadline = GetTickCount64() + 5000;
    HRESULT status;
    while ((status = ID3D11DeviceContext_GetData(immediate, (ID3D11Asynchronous *)event,
            NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE &&
            GetTickCount64() < deadline)
        Sleep(1);
    check(status == S_FALSE ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : status, "transfer completion");
}

static void submit(const struct texture_pair *texture, const char *mode, unsigned sample)
{
    const struct stamp begin = now(true);
    ID3D11DeviceContext_End(immediate, (ID3D11Asynchronous *)event);
    ID3D11DeviceContext_Flush(immediate);
    const struct stamp flushed = now(false);
    const struct stamp waiting = now(true);
    wait_event();
    const struct stamp completed = now(false);
    row(texture, mode, "submit", sample, begin, flushed);
    row(texture, mode, "complete", sample, waiting, completed);
}

static void mapped_copy(const struct texture_pair *texture, const void *pixels,
    unsigned sample, unsigned pitch)
{
    D3D11_MAPPED_SUBRESOURCE map;
    const struct stamp begin = now(true);
    check(ID3D11DeviceContext_Map(immediate, (ID3D11Resource *)texture->staging, 0,
        D3D11_MAP_WRITE, 0, &map), "map staging");
    const struct stamp mapped = now(false);
    const struct stamp copying = now(true);
    if (map.RowPitch == pitch) {
        copy_bytes(map.pData, pixels, (size_t)pitch * texture->height);
    } else {
        for (unsigned y = 0; y < texture->height; ++y)
            copy_bytes((char *)map.pData + (size_t)y * map.RowPitch,
                (const char *)pixels + (size_t)y * pitch, pitch);
    }
    const struct stamp copied = now(false);
    const struct stamp unmapping = now(true);
    ID3D11DeviceContext_Unmap(immediate, (ID3D11Resource *)texture->staging, 0);
    const struct stamp unmapped = now(false);
    row(texture, "mapped", "map", sample, begin, mapped);
    row(texture, "mapped", "copy", sample, copying, copied);
    row(texture, "mapped", "unmap", sample, unmapping, unmapped);
}

static void transfer(const struct texture_pair *texture, const uint32_t *pixels, unsigned sample,
    const char *mode, ID3D11DeviceContext *context)
{
    const struct stamp begin = now(true);
    ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)texture->image,
        0, NULL, pixels, texture->width * sizeof(*pixels), 0);
    const struct stamp updated = now(false);
    if (context == deferred) {
        ID3D11CommandList *commands;
        const struct stamp finishing = now(true);
        check(ID3D11DeviceContext_FinishCommandList(context, FALSE, &commands), "finish command list");
        const struct stamp finished = now(false);
        const struct stamp executing = now(true);
        ID3D11DeviceContext_ExecuteCommandList(immediate, commands, FALSE);
        const struct stamp executed = now(false);
        ID3D11CommandList_Release(commands);
        row(texture, mode, "finish_list", sample, finishing, finished);
        row(texture, mode, "execute_list", sample, executing, executed);
    }
    row(texture, mode, "update", sample, begin, updated);
}

static void measure(unsigned run, unsigned width, unsigned height)
{
    struct texture_pair texture = {.run = run, .width = width, .height = height};
    D3D11_TEXTURE2D_DESC desc = {
        .Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE,
    };
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &texture.image), "create image");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &texture.staging), "create staging");

    const size_t bytes = (size_t)width * height * sizeof(uint32_t);
    uint32_t *pixels = malloc(bytes);
    uint32_t *ram = malloc(bytes);
    check(pixels && ram ? S_OK : E_OUTOFMEMORY, "allocate pixels");
    memset(pixels, 0x88, bytes);
    memset(ram, 0, bytes);

    for (unsigned i = 0; i < Warmup + Samples; ++i) {
        pixels[0] = i + 1;
        const struct stamp begin = now(true);
        copy_bytes(ram, pixels, bytes);
        row(&texture, "ram", "copy", i, begin, now(false));
        mapped_copy(&texture, pixels, i, width * sizeof(*pixels));
    }
    for (unsigned i = 0; i < Warmup + Samples; ++i) {
        pixels[0] = i + 101;
        transfer(&texture, pixels, i, "idle", immediate);
        submit(&texture, "idle", i);
        transfer(&texture, pixels, i, "deferred", deferred);
        submit(&texture, "deferred", i);
    }
    for (unsigned i = 0; i < Warmup + Samples; ++i) {
        pixels[0] = i + 201;
        transfer(&texture, pixels, i, "stream", immediate);
    }
    submit(&texture, "stream_drain", Warmup);

    ID3D11DeviceContext_CopyResource(immediate, (ID3D11Resource *)texture.staging,
        (ID3D11Resource *)texture.image);
    D3D11_MAPPED_SUBRESOURCE map;
    check(ID3D11DeviceContext_Map(immediate, (ID3D11Resource *)texture.staging, 0,
        D3D11_MAP_READ, 0, &map), "validate texture");
    uint32_t value;
    memcpy(&value, map.pData, sizeof(value));
    ID3D11DeviceContext_Unmap(immediate, (ID3D11Resource *)texture.staging, 0);
    check(value == pixels[0] && ram[0] == Warmup + Samples ? S_OK : E_FAIL, "validate texture bytes");

    free(ram);
    free(pixels);
    ID3D11Texture2D_Release(texture.staging);
    ID3D11Texture2D_Release(texture.image);
    fflush(output);
}

int main(void)
{
    output = fopen("Z:\\m6-upload.tsv", "w");
    if (!output)
        return EXIT_FAILURE;
    setvbuf(output, NULL, _IOLBF, 0);
    LARGE_INTEGER ticks;
    if (!QueryPerformanceFrequency(&ticks))
        check(E_FAIL, "performance clock");
    frequency = ticks.QuadPart;
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
        D3D11_SDK_VERSION, &device, NULL, &immediate), "create D3D11 device");
    check(ID3D11Device_CreateDeferredContext(device, 0, &deferred), "create deferred context");
    const D3D11_QUERY_DESC query = {D3D11_QUERY_EVENT, 0};
    check(ID3D11Device_CreateQuery(device, &query, &event), "create event");
    fputs("run\twidth\theight\tmode\tstage\tsample\telapsed_us\tcpu_us\n", output);
    for (unsigned run = 1; run <= Runs; ++run) {
        measure(run, 256, 256);
        measure(run, 960, 540);
        measure(run, 1920, 1080);
    }
    fputs("done\n", output);
    fclose(output);
    ID3D11Query_Release(event);
    ID3D11DeviceContext_Release(deferred);
    ID3D11DeviceContext_Release(immediate);
    ID3D11Device_Release(device);
    return EXIT_SUCCESS;
}
