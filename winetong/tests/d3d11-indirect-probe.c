/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d11-indirect-shaders.h"
#include "d3d11-uav-shaders.h"

static void check(HRESULT hr, const char *step)
{
    if (FAILED(hr)) {
        fprintf(stderr, "WINETONG_D3D11_INDIRECT_ERROR step=%s hr=%08lx\n", step, (unsigned long)hr);
        exit(1);
    }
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

static ID3D11ComputeShader *compute(ID3D11Device *device, const void *code, size_t size)
{
    ID3D11ComputeShader *shader;
    check(ID3D11Device_CreateComputeShader(device, code, size, NULL, &shader), "create-compute");
    return shader;
}

static ID3D11Buffer *buffer(ID3D11Device *device, UINT bytes, UINT bind, UINT misc, UINT stride, const void *data)
{
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = bytes, .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = bind, .MiscFlags = misc, .StructureByteStride = stride,
    };
    const D3D11_SUBRESOURCE_DATA initial = { .pSysMem = data };
    ID3D11Buffer *result;
    check(ID3D11Device_CreateBuffer(device, &desc, data ? &initial : NULL, &result), "create-buffer");
    return result;
}

static ID3D11UnorderedAccessView *buffer_uav(ID3D11Device *device, ID3D11Buffer *buffer, UINT words,
                                            DXGI_FORMAT format, UINT flags)
{
    const D3D11_UNORDERED_ACCESS_VIEW_DESC desc = {
        .Format = format,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = { .NumElements = words, .Flags = flags },
    };
    ID3D11UnorderedAccessView *result;
    check(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)buffer, &desc, &result), "create-uav");
    return result;
}

static void readback(ID3D11DeviceContext *context, ID3D11Resource *source, ID3D11Resource *staging,
                     UINT bytes, UINT rows, void *data)
{
    D3D11_MAPPED_SUBRESOURCE mapped;
    ID3D11DeviceContext_CopyResource(context, staging, source);
    check(ID3D11DeviceContext_Map(context, staging, 0, D3D11_MAP_READ, 0, &mapped), "map");
    for (UINT row = 0; row < rows; row++)
        memcpy((uint8_t *)data + row * bytes, (const uint8_t *)mapped.pData + row * mapped.RowPitch, bytes);
    ID3D11DeviceContext_Unmap(context, staging, 0);
}

enum { DEVICE_WAIT_MS = 15000 };

struct parallel_device {
    HANDLE submitted;
    HANDLE readback_allowed;
    UINT value_bias;
    const char *label;
};

static void require(BOOL ok, const char *step)
{
    check(ok ? S_OK : E_FAIL, step);
}

static int test_uav(ID3D11Device *device, ID3D11DeviceContext *context, const char *label)
{
    enum { WIDTH = 8, HEIGHT = 2, SENTINEL = 0x13579bdf };
    UINT initial[HEIGHT][WIDTH];
    for (UINT y = 0; y < HEIGHT; y++)
        for (UINT x = 0; x < WIDTH; x++)
            initial[y][x] = SENTINEL;

    const UINT bind = D3D11_BIND_UNORDERED_ACCESS;
    const UINT structured = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    ID3D11Buffer *counter = buffer(device, sizeof(initial[0]), bind, structured, sizeof(UINT), initial[0]);
    ID3D11Buffer *append = buffer(device, sizeof(initial[0]), bind, structured, sizeof(UINT), initial[0]);
    ID3D11Buffer *typed = buffer(device, sizeof(initial[0]), bind, 0, 0, initial[0]);
    ID3D11Buffer *counts = buffer(device, sizeof(initial[0]), 0, 0, 0, initial[0]);
    ID3D11UnorderedAccessView *counter_view = buffer_uav(device, counter, WIDTH, DXGI_FORMAT_UNKNOWN,
                                                       D3D11_BUFFER_UAV_FLAG_COUNTER);
    ID3D11UnorderedAccessView *append_view = buffer_uav(device, append, WIDTH, DXGI_FORMAT_UNKNOWN,
                                                      D3D11_BUFFER_UAV_FLAG_APPEND);
    ID3D11UnorderedAccessView *typed_view = buffer_uav(device, typed, WIDTH, DXGI_FORMAT_R32_UINT, 0);

    D3D11_TEXTURE2D_DESC desc = {
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R32_UINT,
        .SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = bind,
    };
    const D3D11_SUBRESOURCE_DATA seed = { .pSysMem = initial, .SysMemPitch = sizeof(initial[0]) };
    ID3D11Texture2D *image, *staging_image;
    check(ID3D11Device_CreateTexture2D(device, &desc, &seed, &image), "uav-texture");
    ID3D11UnorderedAccessView *image_view;
    check(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)image, NULL, &image_view),
          "uav-texture-view");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging_image), "uav-staging-texture");
    const D3D11_BUFFER_DESC staging_desc = { .ByteWidth = sizeof(initial[0]), .Usage = D3D11_USAGE_STAGING,
                                            .CPUAccessFlags = D3D11_CPU_ACCESS_READ };
    ID3D11Buffer *staging;
    check(ID3D11Device_CreateBuffer(device, &staging_desc, NULL, &staging), "uav-staging-buffer");

    ID3D11ComputeShader *count_shader = compute(device, d3d11_uav_count_and_write, sizeof(d3d11_uav_count_and_write));
    ID3D11ComputeShader *append_shader = compute(device, d3d11_uav_append_items, sizeof(d3d11_uav_append_items));
    ID3D11ComputeShader *consume_shader = compute(device, d3d11_uav_consume_items, sizeof(d3d11_uav_consume_items));
    ID3D11UnorderedAccessView *views[] = { counter_view, typed_view, image_view };
    ID3D11UnorderedAccessView *none[] = { NULL, NULL, NULL };
    UINT initial_counts[] = { 2, UINT32_MAX, UINT32_MAX };
    ID3D11DeviceContext_CSSetShader(context, count_shader, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, views, initial_counts);
    ID3D11DeviceContext_Dispatch(context, 3, 1, 1);
    ID3D11DeviceContext_CopyStructureCount(context, counts, 4, counter_view);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, none, NULL);

    initial_counts[0] = UINT32_MAX;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, views, initial_counts);
    ID3D11DeviceContext_Dispatch(context, 2, 1, 1);
    ID3D11DeviceContext_CopyStructureCount(context, counts, 8, counter_view);
    initial_counts[0] = 1;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, views, initial_counts);
    ID3D11DeviceContext_Dispatch(context, 2, 1, 1);
    ID3D11DeviceContext_CopyStructureCount(context, counts, 12, counter_view);

    views[0] = append_view;
    initial_counts[0] = 0;
    ID3D11DeviceContext_CSSetShader(context, append_shader, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, views, initial_counts);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11DeviceContext_CopyStructureCount(context, counts, 16, append_view);
    ID3D11DeviceContext_CSSetShader(context, consume_shader, NULL, 0);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11DeviceContext_CopyStructureCount(context, counts, 20, append_view);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, none, NULL);
    ID3D11DeviceContext_CSSetShader(context, NULL, NULL, 0);

    uint32_t observed_counts[WIDTH], structured_words[WIDTH], typed_words[WIDTH], pixels[HEIGHT][WIDTH];
    readback(context, (ID3D11Resource *)counts, (ID3D11Resource *)staging, sizeof(observed_counts), 1, observed_counts);
    readback(context, (ID3D11Resource *)counter, (ID3D11Resource *)staging, sizeof(structured_words), 1, structured_words);
    readback(context, (ID3D11Resource *)typed, (ID3D11Resource *)staging, sizeof(typed_words), 1, typed_words);
    readback(context, (ID3D11Resource *)image, (ID3D11Resource *)staging_image, sizeof(pixels[0]), HEIGHT, pixels);
    const uint32_t expected_counts[] = { SENTINEL, 5, 7, 3, 3, 0, SENTINEL, SENTINEL };
    const uint32_t expected_structured[] = { SENTINEL, 101, 102, 103, 104, 105, 106, SENTINEL };
    const uint32_t expected_pixels[HEIGHT][WIDTH] = {
        { SENTINEL, 301, 332, 303, 304, 305, 306, SENTINEL },
        { 302, 303, SENTINEL, SENTINEL, SENTINEL, SENTINEL, SENTINEL, SENTINEL },
    };
    const uint32_t expected_typed[] = { 202, 203, 204, 205, 206 };
    const uint32_t consumed[] = { typed_words[0], typed_words[1], typed_words[7] };
    unsigned consumed_mask = 0;
    for (unsigned i = 0; i < 3; i++) {
        switch (consumed[i]) {
        case 41: consumed_mask |= 1; break;
        case 43: consumed_mask |= 2; break;
        case 47: consumed_mask |= 4; break;
        }
    }
    const BOOL counts_ok = !memcmp(observed_counts, expected_counts, sizeof(expected_counts));
    const BOOL structured_ok = !memcmp(structured_words, expected_structured, sizeof(expected_structured));
    const BOOL typed_ok = consumed_mask == 7 && !memcmp(typed_words + 2, expected_typed, sizeof(expected_typed));
    const BOOL image_ok = !memcmp(pixels, expected_pixels, sizeof(expected_pixels));
    printf("WINETONG_D3D11_UAV_RESULT bits=%zu case=%s status=%d counts=%u,%u,%u,%u,%u "
           "structured=%d typed=%d texture=%d consumed=%u,%u,%u texels=%u,%u,%u\n",
           sizeof(void *) * 8, label, !(counts_ok && structured_ok && typed_ok && image_ok),
           observed_counts[1], observed_counts[2], observed_counts[3], observed_counts[4], observed_counts[5],
           structured_ok, typed_ok, image_ok, consumed[0], consumed[1], consumed[2], pixels[0][2], pixels[1][0], pixels[1][1]);

    ID3D11ComputeShader_Release(count_shader);
    ID3D11ComputeShader_Release(append_shader);
    ID3D11ComputeShader_Release(consume_shader);
    ID3D11Buffer_Release(staging);
    ID3D11Texture2D_Release(staging_image);
    ID3D11UnorderedAccessView_Release(image_view);
    ID3D11Texture2D_Release(image);
    ID3D11UnorderedAccessView_Release(typed_view);
    ID3D11UnorderedAccessView_Release(append_view);
    ID3D11UnorderedAccessView_Release(counter_view);
    ID3D11Buffer_Release(counts);
    ID3D11Buffer_Release(typed);
    ID3D11Buffer_Release(append);
    ID3D11Buffer_Release(counter);
    return counts_ok && structured_ok && typed_ok && image_ok;
}

static void check_compute_statistics(ID3D11DeviceContext *context, ID3D11Query *query, const char *label)
{
    D3D11_QUERY_DATA_PIPELINE_STATISTICS stats = { 0 };
    const ULONGLONG start = GetTickCount64();
    HRESULT result;
    do {
        result = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query,
                                           &stats, sizeof(stats), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (result != S_FALSE)
            break;
        Sleep(1);
    } while (GetTickCount64() - start < DEVICE_WAIT_MS);
    printf("WINETONG_D3D11_COMPUTE_STATS bits=%zu case=%s hr=%08lx cs=%llu ia=%llu ps=%llu\n",
           sizeof(void *) * 8, label, (unsigned long)result, (unsigned long long)stats.CSInvocations,
           (unsigned long long)stats.IAVertices, (unsigned long long)stats.PSInvocations);
    require(result == S_OK && stats.CSInvocations == 2 && !stats.IAVertices && !stats.PSInvocations,
            "compute-statistics");
    ID3D11Query_Release(query);
}

static int run_device(UINT value_bias, const char *label, const struct parallel_device *parallel)
{
    static const char seed_source[] =
        "RWByteAddressBuffer args : register(u0);"
        "[numthreads(1,1,1)] void main() { args.Store3(4, uint3(1,1,1)); }";
    static const char vertex_source[] =
        "void main(uint2 vertex : VERTEX, uint slot : SLOT,"
        "          out float4 pos : SV_Position, out uint value : COLOR) {"
        "  uint c=vertex.x; float x = (c==1 || c==4 || c==5) ? 1.0 : 0.0;"
        "  float y = (c==2 || c==3 || c==5) ? 1.0 : -1.0;"
        "  pos = float4((slot+x)*(2.0/3.0)-1.0, y, 0,1);"
        "  value = (slot+1)*10+vertex.y;"
        "}";
    UINT vertices[18][2] = { 0 };
    for (UINT i = 6; i < 18; i++) {
        vertices[i][0] = i % 6;
        vertices[i][1] = i / 6 + value_bias;
    }
    static const UINT instances[] = { 3, 3, 3, 3, 3, 0, 1, 2 };
    static const UINT16 indices[] = { 0, 0, 11, 12, 13, 14, 15, 16 };
    uint32_t initial[20] = { 0 };
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL actual;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &requested, 1,
          D3D11_SDK_VERSION, &device, &actual, &context), "create-device");
    require(actual == requested, "feature-level");

    ID3DBlob *seed_code = compile(seed_source, "cs_5_0");
    ID3D11ComputeShader *seed = compute(device, ID3D10Blob_GetBufferPointer(seed_code),
                                       ID3D10Blob_GetBufferSize(seed_code));
    ID3D10Blob_Release(seed_code);
    ID3D11ComputeShader *fill_args = compute(device, d3d11_indirect_args_shader, sizeof(d3d11_indirect_args_shader));
    const UINT raw_indirect = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    ID3D11Buffer *dispatch_args = buffer(device, 16, D3D11_BIND_UNORDERED_ACCESS, raw_indirect, 0, initial);
    ID3D11Buffer *draw_args = buffer(device, sizeof(initial), D3D11_BIND_UNORDERED_ACCESS, raw_indirect, 0, initial);
    ID3D11Buffer *marks = buffer(device, 16, D3D11_BIND_UNORDERED_ACCESS,
                                D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(uint32_t), initial);
    ID3D11UnorderedAccessView *seed_view = buffer_uav(device, dispatch_args, 4, DXGI_FORMAT_R32_TYPELESS,
                                                     D3D11_BUFFER_UAV_FLAG_RAW);
    ID3D11UnorderedAccessView *views[] = {
        buffer_uav(device, draw_args, 20, DXGI_FORMAT_R32_TYPELESS, D3D11_BUFFER_UAV_FLAG_RAW),
        buffer_uav(device, marks, 4, DXGI_FORMAT_UNKNOWN, 0),
    };
    ID3D11UnorderedAccessView *none[] = { NULL, NULL };
    ID3D11Query *statistics = NULL;
    if (!parallel && GetEnvironmentVariableA("WINETONG_D3D11_QUERY_STATISTICS", NULL, 0)) {
        const D3D11_QUERY_DESC query = { .Query = D3D11_QUERY_PIPELINE_STATISTICS };
        check(ID3D11Device_CreateQuery(device, &query, &statistics), "create-statistics-query");
        ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)statistics);
    }
    ID3D11DeviceContext_CSSetShader(context, seed, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &seed_view, NULL);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11DeviceContext_CSSetShader(context, fill_args, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 2, views, NULL);
    ID3D11DeviceContext_DispatchIndirect(context, dispatch_args, 4);
    if (statistics)
        ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)statistics);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 2, none, NULL);

    ID3DBlob *vs_code = compile(vertex_source, "vs_5_0");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    check(ID3D11Device_CreateVertexShader(device, ID3D10Blob_GetBufferPointer(vs_code),
          ID3D10Blob_GetBufferSize(vs_code), NULL, &vs), "create-vertex");
    check(ID3D11Device_CreatePixelShader(device, d3d11_indirect_fragment_shader,
          sizeof(d3d11_indirect_fragment_shader), NULL, &ps), "create-pixel");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        { "VERTEX", 0, DXGI_FORMAT_R32G32_UINT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "SLOT", 0, DXGI_FORMAT_R32_UINT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    };
    ID3D11InputLayout *layout;
    check(ID3D11Device_CreateInputLayout(device, elements, 2, ID3D10Blob_GetBufferPointer(vs_code),
          ID3D10Blob_GetBufferSize(vs_code), &layout), "create-input-layout");
    ID3D10Blob_Release(vs_code);
    ID3D11Buffer *vertex_buffers[] = {
        buffer(device, sizeof(vertices), D3D11_BIND_VERTEX_BUFFER, 0, 0, vertices),
        buffer(device, sizeof(instances), D3D11_BIND_VERTEX_BUFFER, 0, 0, instances),
    };
    ID3D11Buffer *index = buffer(device, sizeof(indices), D3D11_BIND_INDEX_BUFFER, 0, 0, indices);
    const UINT strides[] = { sizeof(vertices[0]), sizeof(instances[0]) }, offsets[] = { 0, 0 };
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 2, vertex_buffers, strides, offsets);
    ID3D11DeviceContext_IASetIndexBuffer(context, index, DXGI_FORMAT_R16_UINT, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);

    D3D11_TEXTURE2D_DESC desc = {
        .Width = 3, .Height = 1, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R32_UINT,
        .SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    ID3D11Texture2D *target, *staging_target;
    ID3D11RenderTargetView *rtv;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &target), "create-target");
    check(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv), "create-rtv");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging_target), "create-staging-target");
    const D3D11_BUFFER_DESC staging_desc = { .ByteWidth = 16, .Usage = D3D11_USAGE_STAGING,
                                            .CPUAccessFlags = D3D11_CPU_ACCESS_READ };
    ID3D11Buffer *staging_marks;
    check(ID3D11Device_CreateBuffer(device, &staging_desc, NULL, &staging_marks), "create-staging-buffer");
    const D3D11_RASTERIZER_DESC raster_desc = {
        .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE,
    };
    ID3D11RasterizerState *raster;
    check(ID3D11Device_CreateRasterizerState(device, &raster_desc, &raster), "create-rasterizer");
    const D3D11_VIEWPORT viewport = { .Width = 3, .Height = 1, .MaxDepth = 1 };
    const float clear[] = { 0, 0, 0, 0 };
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, NULL, 1, 1, &views[1], NULL);
    ID3D11DeviceContext_DrawInstancedIndirect(context, draw_args, 16);
    ID3D11DeviceContext_DrawInstancedIndirect(context, draw_args, 32);
    ID3D11DeviceContext_DrawIndexedInstancedIndirect(context, draw_args, 52);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 0, NULL, NULL, 1, 1, none, NULL);

    if (parallel) {
        /* Keep both devices alive and submit on both before either Map can
         * wait for its own GPU work. */
        ID3D11DeviceContext_Flush(context);
        require(SetEvent(parallel->submitted), "signal-submission");
        require(WaitForSingleObject(parallel->readback_allowed, DEVICE_WAIT_MS) == WAIT_OBJECT_0,
                "wait-for-peer-submission");
    }

    uint32_t color[3], counters[4];
    readback(context, (ID3D11Resource *)target, (ID3D11Resource *)staging_target, sizeof(color), 1, color);
    readback(context, (ID3D11Resource *)marks, (ID3D11Resource *)staging_marks, sizeof(counters), 1, counters);
    const uint32_t expected_color[] = { 11 + value_bias, 22 + value_bias, 31 + value_bias };
    const uint32_t expected_counters[] = { 112 + value_bias, 224 + value_bias, 334 + value_bias, 0x13579bdf };
    int match = !memcmp(color, expected_color, sizeof(color)) && !memcmp(counters, expected_counters, sizeof(counters));
    printf("WINETONG_D3D11_INDIRECT_RESULT bits=%zu actual=%04x status=%d case=%s color=%u,%u,%u marks=%u,%u,%u,%08x\n",
           sizeof(void *) * 8, (unsigned)actual, !match, label, color[0], color[1], color[2],
           counters[0], counters[1], counters[2], counters[3]);

    if (statistics)
        check_compute_statistics(context, statistics, label);
    ID3D11DeviceContext_ClearState(context);
    if (!parallel && !test_uav(device, context, label))
        match = 0;
    ID3D11RasterizerState_Release(raster);
    ID3D11Buffer_Release(staging_marks);
    ID3D11Texture2D_Release(staging_target);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(target);
    ID3D11Buffer_Release(index);
    ID3D11Buffer_Release(vertex_buffers[1]);
    ID3D11Buffer_Release(vertex_buffers[0]);
    ID3D11InputLayout_Release(layout);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11UnorderedAccessView_Release(views[1]);
    ID3D11UnorderedAccessView_Release(views[0]);
    ID3D11UnorderedAccessView_Release(seed_view);
    ID3D11Buffer_Release(marks);
    ID3D11Buffer_Release(draw_args);
    ID3D11Buffer_Release(dispatch_args);
    ID3D11ComputeShader_Release(fill_args);
    ID3D11ComputeShader_Release(seed);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !match;
}

static DWORD WINAPI run_parallel_device(void *data)
{
    const struct parallel_device *parallel = data;
    return run_device(parallel->value_bias, parallel->label, parallel);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (run_device(0, "initial", NULL))
        return 1;

    HANDLE readback_allowed = CreateEventW(NULL, TRUE, FALSE, NULL);
    require(readback_allowed != NULL, "create-readback-event");
    struct parallel_device devices[] = {
        { .readback_allowed = readback_allowed, .value_bias = 100, .label = "parallel-a" },
        { .readback_allowed = readback_allowed, .value_bias = 200, .label = "parallel-b" },
    };
    HANDLE threads[2], submitted[2];
    for (unsigned i = 0; i < 2; i++) {
        devices[i].submitted = submitted[i] = CreateEventW(NULL, TRUE, FALSE, NULL);
        require(submitted[i] != NULL, "create-submission-event");
        threads[i] = CreateThread(NULL, 0, run_parallel_device, &devices[i], 0, NULL);
        require(threads[i] != NULL, "create-device-thread");
    }
    require(WaitForMultipleObjects(2, submitted, TRUE, DEVICE_WAIT_MS) == WAIT_OBJECT_0,
            "wait-for-both-submissions");
    require(SetEvent(readback_allowed), "allow-readbacks");
    require(WaitForMultipleObjects(2, threads, TRUE, DEVICE_WAIT_MS) == WAIT_OBJECT_0,
            "wait-for-device-release");
    DWORD results[2];
    for (unsigned i = 0; i < 2; i++) {
        require(GetExitCodeThread(threads[i], &results[i]), "device-thread-result");
        CloseHandle(threads[i]);
        CloseHandle(submitted[i]);
    }
    CloseHandle(readback_allowed);
    require(results[0] == 0 && results[1] == 0, "parallel-device-readback");
    if (run_device(300, "recreated", NULL))
        return 1;

    printf("WINETONG_D3D11_LIFECYCLE_RESULT bits=%zu status=0 devices=4 parallel=2\n", sizeof(void *) * 8);
    return 0;
}
