/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d11-tessellation-shaders.h"
#include "d3d11-tessellation-mixed-shaders.h"

enum {
    WIDTH = 64, HEIGHT = 32, COMPUTE_GROUPS = 7, COMPUTE_INVOCATIONS = 2 * COMPUTE_GROUPS,
    LARGE_INSTANCES = 256, STREAM_PRIMITIVE_VERTICES = 3, STREAM_PREFIX = 16,
};
enum domain { TRIANGLE, QUAD, ISOLINE };
enum statistics_stage { GEOMETRY_STATISTICS = 1, COMPUTE_STATISTICS = 2 };
static const uint32_t draw_color = 0xff1dad29;

struct draw_result {
    int image;
    int statistics;
    int stream;
    UINT64 domain_invocations;
};

struct counted_draw {
    const char *name;
    float factor;
    UINT instances;
    UINT points, primitives, pixels;
};

struct tessellation_case {
    const char *name;
    enum domain domain;
    float factor;
    const uint32_t *hs;
    size_t hs_size;
    const uint32_t *ds;
    size_t ds_size;
    UINT instances;
    ID3D11Buffer *indirect_args;
    const struct counted_draw *counts;
    int indexed;
};

struct stream_vertex {
    float position[4];
    float color[4];
};

struct stream_capture {
    ID3D11GeometryShader *shader;
    ID3D11Buffer *buffer;
    ID3D11Buffer *readback;
    ID3D11Query *query;
    UINT bytes;
    UINT prefix;
    UINT written;
    UINT needed;
};

static void check(HRESULT hr, const char *step)
{
    if (FAILED(hr)) {
        fprintf(stderr, "WINETONG_D3D11_TESS_ERROR step=%s hr=%08lx\n", step, (unsigned long)hr);
        exit(1);
    }
}

static HRESULT read_query(ID3D11DeviceContext *context, ID3D11Query *query, void *data, UINT size)
{
    const ULONGLONG deadline = GetTickCount64() + 4000;
    HRESULT hr;
    while ((hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query, data, size, 0)) == S_FALSE &&
           GetTickCount64() < deadline)
        Sleep(1);
    return hr;
}

static int check_empty_query(ID3D11Device *device, ID3D11DeviceContext *context)
{
    const D3D11_QUERY_DESC desc = { .Query = D3D11_QUERY_PIPELINE_STATISTICS };
    ID3D11Query *query;
    check(ID3D11Device_CreateQuery(device, &desc, &query), "create-empty-statistics");
    ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    D3D11_QUERY_DATA_PIPELINE_STATISTICS result, expected = { 0 };
    memset(&result, 0xff, sizeof(result));
    const HRESULT hr = read_query(context, query, &result, sizeof(result));
    const int match = hr == S_OK && !memcmp(&result, &expected, sizeof(result));
    printf("WINETONG_D3D11_TESS_EMPTY hr=%08lx match=%d\n", (unsigned long)hr, match);
    ID3D11Query_Release(query);
    return match;
}

#ifdef WINETONG_TEST_LOGICAL_INSTANCE
static ID3DBlob *compile(const char *source, const char *profile)
{
    ID3DBlob *code = NULL, *errors = NULL;
    HRESULT hr = D3DCompile(source, strlen(source), NULL, NULL, NULL, "main", profile, 0, 0, &code, &errors);
    if (errors) {
        if (FAILED(hr))
            fputs(ID3D10Blob_GetBufferPointer(errors), stderr);
        ID3D10Blob_Release(errors);
    }
    check(hr, profile);
    return code;
}
#endif

static int check_pixels(const D3D11_MAPPED_SUBRESOURCE *mapped, enum domain domain, unsigned *pixels, unsigned *rows)
{
    int valid = 1;
    uint64_t coverage[HEIGHT] = { 0 };
    *pixels = 0;
    *rows = 0;
    for (unsigned y = 0; y < HEIGHT; y++) {
        const uint32_t *row = (const void *)((const uint8_t *)mapped->pData + y * mapped->RowPitch);
        unsigned row_pixels = 0;
        for (unsigned x = 0; x < WIDTH; x++) {
            if (row[x] == 0)
                continue;
            if (row[x] != draw_color || x < 3 || x > 28 || y < 3 || y > 28) {
                if (valid)
                    printf("WINETONG_D3D11_TESS_PIXEL x=%u y=%u actual=%08x expected=%08x\n",
                           x, y, row[x], draw_color);
                valid = 0;
            }
            row_pixels++;
            coverage[y] |= UINT64_C(1) << x;
        }
        *pixels += row_pixels;
        *rows += row_pixels != 0;
    }
    if (domain == TRIANGLE) {
        const uint8_t *memory = mapped->pData;
        const uint32_t *inside = (const void *)(memory + 24 * mapped->RowPitch);
        const uint32_t *outside = (const void *)(memory + 7 * mapped->RowPitch);
        valid &= inside[7] == draw_color && outside[24] == 0 && *pixels >= 260 && *pixels <= 312;
    } else if (domain == QUAD) {
        valid &= *pixels == 576 && *rows == 24;
    } else {
        valid &= *pixels >= 88 && *pixels <= 100 && *rows == 4;
        if (!valid) {
            for (unsigned y = 0; y < HEIGHT; y++) {
                if (coverage[y])
                    printf("WINETONG_D3D11_TESS_LINE row=%u coverage=%016llx\n", y,
                           (unsigned long long)coverage[y]);
            }
        }
    }
    return valid;
}

static int check_capture(ID3D11DeviceContext *context, const struct stream_capture *stream,
                         const char *name)
{
    const UINT query_size = ID3D11Query_GetDataSize(stream->query);
    D3D11_QUERY_DATA_SO_STATISTICS counts = { 0 };
    const HRESULT hr = read_query(context, stream->query, &counts, sizeof(counts));
    int matches = hr == S_OK && query_size == sizeof(counts) &&
        counts.NumPrimitivesWritten == stream->written && counts.PrimitivesStorageNeeded == stream->needed;

    D3D11_MAPPED_SUBRESOURCE mapped;
    check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)stream->readback,
                                0, D3D11_MAP_READ, 0, &mapped), "map-stream-output");
    const uint8_t *memory = mapped.pData;
    const struct stream_vertex *vertices = (const void *)(memory + stream->prefix);
    const UINT captured_bytes = stream->written * STREAM_PRIMITIVE_VERTICES * sizeof(*vertices);
    unsigned guard_errors = 0, vertex_errors = 0, triangle_errors = 0;
    for (UINT i = 0; i < stream->prefix; ++i)
        guard_errors += memory[i] != 0xa5;
    for (UINT i = stream->prefix + captured_bytes; i < stream->bytes; ++i)
        guard_errors += memory[i] != 0xa5;

    const float expected_color[4] = { 41.0f / 255.0f, 173.0f / 255.0f, 29.0f / 255.0f, 1 };
    float twice_area = 0;
    for (UINT i = 0; i < stream->written; ++i) {
        const struct stream_vertex *triangle = vertices + i * STREAM_PRIMITIVE_VERTICES;
        for (UINT j = 0; j < STREAM_PRIMITIVE_VERTICES; ++j) {
            const float *p = triangle[j].position;
            /* This is the left triangle after HS halves the control points. */
            const float diagonal = (p[0] + 0.875f) * 2.0f + p[1];
            int valid = p[0] >= -0.87501f && p[1] >= -0.75001f && diagonal <= 0.75001f &&
                p[2] == 0.5f && p[3] == 1;
            for (UINT k = 0; k < 4; ++k) {
                const float error = triangle[j].color[k] - expected_color[k];
                valid &= error >= -0.000001f && error <= 0.000001f;
            }
            vertex_errors += !valid;
        }
        const float *a = triangle[0].position, *b = triangle[1].position, *c = triangle[2].position;
        const float area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
        triangle_errors += !(area < 0 || area > 0);
        twice_area += area < 0 ? -area : area;
    }
    if (vertex_errors && !strncmp(name, "tri-stream-direct", sizeof("tri-stream-direct") - 1)) {
        for (UINT i = 0; i < 3 * STREAM_PRIMITIVE_VERTICES; ++i) {
            const float *p = vertices[i].position;
            const float *c = vertices[i].color;
            printf("WINETONG_D3D11_TESS_SO_VERTEX name=%s i=%u position=%.8g,%.8g,%.8g,%.8g color=%.8g,%.8g,%.8g,%.8g\n",
                   name, i, p[0], p[1], p[2], p[3], c[0], c[1], c[2], c[3]);
        }
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)stream->readback, 0);

    /* A full capture tessellates the complete input triangle per instance.
     * The tessellator is free to choose the output triangle order.
     */
    const float expected_area = 1.125f * (stream->needed / 24);
    if (stream->written == stream->needed)
        matches &= twice_area >= expected_area - 0.001f && twice_area <= expected_area + 0.001f;
    matches &= !guard_errors && !vertex_errors && !triangle_errors;
    printf("WINETONG_D3D11_TESS_SO name=%s hr=%08lx query_bytes=%u written=%llu needed=%llu"
           " expected_written=%u expected_needed=%u captured_bytes=%u guards=%u vertices=%u triangles=%u"
           " prefix=%u area2=%.5f match=%d\n",
           name, (unsigned long)hr, query_size, counts.NumPrimitivesWritten, counts.PrimitivesStorageNeeded,
           stream->written, stream->needed, captured_bytes, guard_errors, vertex_errors, triangle_errors,
           stream->prefix, twice_area, matches);
    return matches;
}

static struct draw_result draw_case(ID3D11Device *device, ID3D11DeviceContext *context,
                                    ID3D11RenderTargetView *rtv, ID3D11Texture2D *target,
                                    ID3D11Texture2D *readback, ID3D11Buffer *vertices,
                                    const struct tessellation_case *test, unsigned stages,
                                    const struct stream_capture *stream)
{
    printf("WINETONG_D3D11_TESS_CASE name=%s\n", test->name);
    const float points[][3] = {
        { -1.75f, -1.50f, test->factor }, { -0.25f, -1.50f, -7 },
        { -1.75f,  1.50f, -7 },           { -0.25f,  1.50f, 41 },
        {  0.25f, -1.50f, 0 },            {  1.75f, -1.50f, -7 },
        {  0.25f,  1.50f, -7 },           {  1.75f,  1.50f, 97 },
    };
    ID3D11HullShader *hs;
    ID3D11DomainShader *ds;
    check(ID3D11Device_CreateHullShader(device, test->hs, test->hs_size, NULL, &hs), "create-hull");
    check(ID3D11Device_CreateDomainShader(device, test->ds, test->ds_size, NULL, &ds), "create-domain");
    ID3D11DeviceContext_HSSetShader(context, hs, NULL, 0);
    ID3D11DeviceContext_DSSetShader(context, ds, NULL, 0);
    ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)vertices, 0, NULL, points, 0, 0);

    const D3D11_QUERY_DESC desc = { .Query = D3D11_QUERY_PIPELINE_STATISTICS };
    ID3D11Query *query;
    check(ID3D11Device_CreateQuery(device, &desc, &query), "create-pipeline-statistics");
    const float clear[] = { 0, 0, 0, 0 };
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
    if (stream) {
        ID3D11DeviceContext_SOSetTargets(context, 1, &stream->buffer, &stream->prefix);
    }
    ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
    if (stream)
        ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)stream->query);
    printf("WINETONG_D3D11_TESS_PHASE name=%s step=draw\n", test->name);
    if (test->indirect_args)
        ID3D11DeviceContext_DrawIndexedInstancedIndirect(context, test->indirect_args, 0);
    else if (test->indexed)
        ID3D11DeviceContext_DrawIndexedInstanced(context, 8, test->instances, 0, 0, 0);
    else if (test->instances > 1)
        ID3D11DeviceContext_DrawInstanced(context, 8, test->instances, 0, 0);
    else
        ID3D11DeviceContext_Draw(context, 8, 0);
    if (stream) {
        ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)stream->query);
        ID3D11DeviceContext_SOSetTargets(context, 0, NULL, NULL);
    }
    if (stages & COMPUTE_STATISTICS)
        ID3D11DeviceContext_Dispatch(context, COMPUTE_GROUPS, 1, 1);
    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    ID3D11Query *completion = NULL;
    const int verify_fields = stages || test->counts || getenv("WINETONG_TEST_DXVK_STATISTICS_FIELDS") != NULL;
    ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)readback, (ID3D11Resource *)target);
    if (stream)
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)stream->readback,
                                        (ID3D11Resource *)stream->buffer);
    if (verify_fields) {
        const D3D11_QUERY_DESC done = { .Query = D3D11_QUERY_EVENT };
        check(ID3D11Device_CreateQuery(device, &done, &completion), "create-completion-event");
        ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)completion);
    }
    D3D11_QUERY_DATA_PIPELINE_STATISTICS stats = { 0 };
    int submission_complete = 1;
    if (completion) {
        BOOL done = FALSE;
        const HRESULT event_hr = read_query(context, completion, &done, sizeof(done));
        submission_complete = event_hr == S_OK && done;
        printf("WINETONG_D3D11_TESS_PHASE name=%s step=completion hr=%08lx signaled=%d\n",
               test->name, (unsigned long)event_hr, submission_complete);
        ID3D11Query_Release(completion);
    }
    unsigned pixels = 0, rows = 0;
    int pixel_match = 0;
    int stream_match = stream == NULL;
    if (submission_complete) {
        D3D11_MAPPED_SUBRESOURCE mapped;
        check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)readback, 0,
                                    D3D11_MAP_READ, 0, &mapped), "map");
        if (stream) {
            for (unsigned y = 0; y < HEIGHT; ++y) {
                const uint32_t *row = (const void *)((const uint8_t *)mapped.pData + y * mapped.RowPitch);
                for (unsigned x = 0; x < WIDTH; ++x)
                    pixels += row[x] != 0;
            }
            pixel_match = pixels == 0;
        } else {
            pixel_match = check_pixels(&mapped, test->domain, &pixels, &rows);
            if (test->counts)
                pixel_match &= pixels == test->counts->pixels;
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)readback, 0);
        if (stream)
            stream_match = check_capture(context, stream, test->name);
    }
    const UINT query_size = ID3D11Query_GetDataSize(query);
    printf("WINETONG_D3D11_TESS_PHASE name=%s step=query-read bytes=%u\n", test->name, query_size);
    const HRESULT hr = submission_complete ? read_query(context, query, &stats, sizeof(stats)) : S_FALSE;
    check(hr, "pipeline-statistics");
    int statistics_match = submission_complete && hr == S_OK && query_size == sizeof(stats) &&
        stats.HSInvocations >= 2 && stats.DSInvocations > 4;
    if (verify_fields) {
        const UINT64 primitives = test->counts ? test->counts->primitives * (UINT64)test->instances : 24;
        const UINT64 geometry = stages & GEOMETRY_STATISTICS ? primitives : 0;
        const UINT64 input_vertices = 8 * (UINT64)test->instances;
        const UINT64 patches = 2 * (UINT64)test->instances;
        int fields_match = stats.IAVertices == input_vertices && stats.IAPrimitives == patches &&
            stats.VSInvocations == input_vertices && stats.GSInvocations == geometry && stats.GSPrimitives == geometry &&
            stats.HSInvocations == patches && stats.DSInvocations > 4 &&
            stats.CSInvocations == (stages & COMPUTE_STATISTICS ? COMPUTE_INVOCATIONS : 0);
        if (test->counts) {
            /* One surviving domain and one culled patch per instance. */
            const UINT64 raster_primitives = stream ? 0 : primitives;
            const UINT64 fragments = stream ? 0 : test->counts->pixels * (UINT64)test->instances;
            fields_match &= stats.CInvocations == raster_primitives && stats.CPrimitives == raster_primitives &&
                stats.PSInvocations == fragments &&
                stats.DSInvocations == test->counts->points * (UINT64)test->instances;
        } else {
            fields_match &= stats.CInvocations && stats.CPrimitives && stats.PSInvocations;
        }
        statistics_match &= fields_match;
        printf("WINETONG_D3D11_TESS_FIELDS name=%s hr=%08lx ia_vertices=%llu ia_patches=%llu vs=%llu gs=%llu gs_output=%llu"
               " clip_input=%llu clip_output=%llu ps=%llu hs=%llu ds=%llu cs=%llu match=%d\n",
               test->name, (unsigned long)hr, stats.IAVertices, stats.IAPrimitives, stats.VSInvocations,
               stats.GSInvocations, stats.GSPrimitives, stats.CInvocations, stats.CPrimitives, stats.PSInvocations,
               stats.HSInvocations, stats.DSInvocations, stats.CSInvocations, statistics_match);
    }
    const int match = pixel_match && statistics_match && stream_match;
    printf("WINETONG_D3D11_TESS_SAMPLE name=%s pixels=%u rows=%u hull=%llu domain=%llu match=%d\n",
           test->name, pixels, rows, stats.HSInvocations, stats.DSInvocations, match);
    if (!match) {
        printf("WINETONG_D3D11_TESS_STATS name=%s hr=%08lx image=%d ia_vertices=%llu ia_patches=%llu vs=%llu ps=%llu\n",
               test->name, (unsigned long)hr, pixel_match, stats.IAVertices, stats.IAPrimitives,
               stats.VSInvocations, stats.PSInvocations);
    }

    ID3D11Query_Release(query);
    ID3D11HullShader_Release(hs);
    ID3D11DomainShader_Release(ds);
    return (struct draw_result){ pixel_match, statistics_match, stream_match, stats.DSInvocations };
}

static ID3D11UnorderedAccessView *create_compute_output(ID3D11Device *device, UINT entries,
                                                        const uint32_t *values, ID3D11Buffer **buffer)
{
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = entries * sizeof(uint32_t), .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
    };
    const D3D11_SUBRESOURCE_DATA initial = { .pSysMem = values };
    const D3D11_UNORDERED_ACCESS_VIEW_DESC view = {
        .Format = DXGI_FORMAT_R32_UINT, .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = { .NumElements = entries },
    };
    ID3D11UnorderedAccessView *uav;
    check(ID3D11Device_CreateBuffer(device, &desc, values ? &initial : NULL, buffer), "create-compute-buffer");
    check(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)*buffer, &view, &uav), "create-compute-uav");
    return uav;
}

static struct draw_result draw_mixed_case(ID3D11Device *device, ID3D11DeviceContext *context,
                                          ID3D11RenderTargetView *rtv, ID3D11Texture2D *target,
                                          ID3D11Texture2D *readback, ID3D11Buffer *vertices,
                                          const struct tessellation_case *test, unsigned stages)
{
    ID3D11GeometryShader *gs = NULL;
    if (stages & GEOMETRY_STATISTICS) {
        check(ID3D11Device_CreateGeometryShader(device, mixed_geometry, sizeof(mixed_geometry), NULL, &gs),
              "create-geometry");
        ID3D11DeviceContext_GSSetShader(context, gs, NULL, 0);
    }
    if (!(stages & COMPUTE_STATISTICS)) {
        const struct draw_result result = draw_case(device, context, rtv, target, readback, vertices, test, stages, NULL);
        ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);
        if (gs)
            ID3D11GeometryShader_Release(gs);
        return result;
    }

    ID3D11ComputeShader *cs;
    check(ID3D11Device_CreateComputeShader(device, mixed_compute, sizeof(mixed_compute), NULL, &cs),
          "create-compute");

    ID3D11Buffer *storage, *staging;
    const uint32_t zero[COMPUTE_INVOCATIONS] = { 0 };
    ID3D11UnorderedAccessView *uav = create_compute_output(device, COMPUTE_INVOCATIONS, zero, &storage);
    const D3D11_BUFFER_DESC buffer = {
        .ByteWidth = sizeof(zero), .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    check(ID3D11Device_CreateBuffer(device, &buffer, NULL, &staging), "create-compute-readback");

    ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);
    struct draw_result result = draw_case(device, context, rtv, target, readback, vertices, test, stages, NULL);
    ID3D11UnorderedAccessView *unbound = NULL;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &unbound, NULL);
    ID3D11DeviceContext_CSSetShader(context, NULL, NULL, 0);
    ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)storage);
    D3D11_MAPPED_SUBRESOURCE mapped;
    check(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped), "map-compute");
    const uint32_t *values = mapped.pData;
    unsigned matches = 0;
    for (unsigned i = 0; i < COMPUTE_INVOCATIONS; ++i)
        matches += values[i] == i + 1;
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    printf("WINETONG_D3D11_TESS_COMPUTE matched=%u expected=%u\n", matches, COMPUTE_INVOCATIONS);
    result.statistics &= matches == COMPUTE_INVOCATIONS;

    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(staging);
    ID3D11Buffer_Release(storage);
    ID3D11ComputeShader_Release(cs);
    if (gs)
        ID3D11GeometryShader_Release(gs);
    return result;
}

static ID3D11Buffer *bind_index_buffer(ID3D11Device *device, ID3D11DeviceContext *context)
{
    const uint16_t indices[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const D3D11_BUFFER_DESC index_desc = {
        .ByteWidth = sizeof(indices), .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_INDEX_BUFFER,
    };
    const D3D11_SUBRESOURCE_DATA index_data = { .pSysMem = indices };
    ID3D11Buffer *index_buffer;
    check(ID3D11Device_CreateBuffer(device, &index_desc, &index_data, &index_buffer), "create-indirect-index-buffer");
    ID3D11DeviceContext_IASetIndexBuffer(context, index_buffer, DXGI_FORMAT_R16_UINT, 0);
    return index_buffer;
}

static ID3D11Buffer *create_indirect_args(ID3D11Device *device, ID3D11DeviceContext *context, UINT instances)
{
    const D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS arguments = { .IndexCountPerInstance = 8 };
    const D3D11_BUFFER_DESC args_desc = {
        .ByteWidth = sizeof(arguments), .Usage = D3D11_USAGE_DEFAULT, .MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,
    };
    const D3D11_SUBRESOURCE_DATA args_data = { .pSysMem = &arguments };
    ID3D11Buffer *args;
    check(ID3D11Device_CreateBuffer(device, &args_desc, &args_data, &args), "create-indirect-args");

    ID3D11ComputeShader *shader;
    check(ID3D11Device_CreateComputeShader(device, mixed_compute, sizeof(mixed_compute), NULL, &shader),
          "create-indirect-compute");
    ID3D11Buffer *storage;
    const UINT groups = (instances + 1) / 2;
    ID3D11UnorderedAccessView *uav = create_compute_output(device, groups * 2, NULL, &storage);
    ID3D11DeviceContext_CSSetShader(context, shader, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);
    ID3D11DeviceContext_Dispatch(context, groups, 1, 1);
    ID3D11UnorderedAccessView *unbound = NULL;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &unbound, NULL);
    ID3D11DeviceContext_CSSetShader(context, NULL, NULL, 0);

    /* The last UAV entry written by compute supplies InstanceCount. */
    const D3D11_BOX last = { (instances - 1) * sizeof(uint32_t), 0, 0, instances * sizeof(uint32_t), 1, 1 };
    ID3D11DeviceContext_CopySubresourceRegion(context, (ID3D11Resource *)args, 0,
        offsetof(D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS, InstanceCount), 0, 0,
        (ID3D11Resource *)storage, 0, &last);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(storage);
    ID3D11ComputeShader_Release(shader);
    return args;
}

static int check_indirect_case(ID3D11Device *device, ID3D11DeviceContext *context,
                               ID3D11RenderTargetView *rtv, ID3D11Texture2D *target,
                               ID3D11Texture2D *readback, ID3D11Buffer *vertices,
                               struct tessellation_case test, const struct counted_draw *indirect)
{
    ID3D11Buffer *index_buffer = bind_index_buffer(device, context);
    test.indirect_args = create_indirect_args(device, context, indirect->instances);
    test.name = indirect->name;
    test.instances = indirect->instances;
    test.factor = indirect->factor;
    test.counts = indirect;
    const struct draw_result result = draw_case(device, context, rtv, target, readback, vertices, &test, 0, NULL);
    const UINT64 expected = indirect->points * (UINT64)test.instances;
    const int match = result.image && result.statistics;
    printf("WINETONG_D3D11_TESS_INDIRECT name=%s instances=%u domain=%llu expected=%llu match=%d\n",
           test.name, test.instances, result.domain_invocations, expected, match);

    ID3D11DeviceContext_IASetIndexBuffer(context, NULL, DXGI_FORMAT_UNKNOWN, 0);
    ID3D11Buffer_Release(test.indirect_args);
    ID3D11Buffer_Release(index_buffer);
    return match;
}

static struct stream_capture create_stream_capture(ID3D11Device *device, UINT written, UINT needed, UINT prefix)
{
    struct stream_capture stream = {
        /* Keep both prefix variants on the same allocation and binding range. */
        .bytes = STREAM_PREFIX + (written * STREAM_PRIMITIVE_VERTICES + 2) * sizeof(struct stream_vertex),
        .prefix = prefix,
        .written = written,
        .needed = needed,
    };
    const D3D11_SO_DECLARATION_ENTRY declaration[] = {
        { .SemanticName = "SV_POSITION", .ComponentCount = 4 },
        { .SemanticName = "COLOR", .ComponentCount = 4 },
    };
    const UINT stride = sizeof(struct stream_vertex);
    check(ID3D11Device_CreateGeometryShaderWithStreamOutput(device, mixed_geometry, sizeof(mixed_geometry),
        declaration, sizeof(declaration) / sizeof(declaration[0]), &stride, 1,
        D3D11_SO_NO_RASTERIZED_STREAM, NULL, &stream.shader), "create-tess-stream-geometry");
    const D3D11_QUERY_DESC query = { .Query = D3D11_QUERY_SO_STATISTICS };
    check(ID3D11Device_CreateQuery(device, &query, &stream.query), "create-tess-stream-query");

    uint8_t *const sentinels = malloc(stream.bytes);
    if (!sentinels)
        check(E_OUTOFMEMORY, "alloc-tess-stream-sentinels");
    memset(sentinels, 0xa5, stream.bytes);
    const D3D11_SUBRESOURCE_DATA initial = { .pSysMem = sentinels };
    D3D11_BUFFER_DESC buffer = {
        .ByteWidth = stream.bytes, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_STREAM_OUTPUT,
    };
    check(ID3D11Device_CreateBuffer(device, &buffer, &initial, &stream.buffer), "create-tess-stream-buffer");
    free(sentinels);
    buffer.Usage = D3D11_USAGE_STAGING;
    buffer.BindFlags = 0;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateBuffer(device, &buffer, NULL, &stream.readback), "create-tess-stream-readback");
    return stream;
}

static int check_tessellation_compat(ID3D11Device *device, ID3D11DeviceContext *context,
                                    ID3D11RenderTargetView *rtv, ID3D11Texture2D *target,
                                    ID3D11Texture2D *readback, ID3D11Buffer *vertices,
                                    struct tessellation_case test)
{
    const struct counted_draw expected = {
        .factor = 4, .instances = 17, .points = 19, .primitives = 24, .pixels = 276,
    };
    ID3D11Buffer *index_buffer = bind_index_buffer(device, context);
    ID3D11Buffer *indirect_args = create_indirect_args(device, context, expected.instances);
    test.counts = &expected;
    test.factor = expected.factor;
    test.instances = expected.instances;
    const unsigned stages = GEOMETRY_STATISTICS | COMPUTE_STATISTICS;
    const UINT stream_primitives = expected.primitives * expected.instances;
    const struct {
        const char *name;
        int indexed, indirect;
        UINT stream_limit, stream_prefix;
    } cases[] = {
        { "tri-visible-gs-direct", 0, 0, 0, 0 },
        { "tri-visible-gs-indexed", 1, 0, 0, 0 },
        { "tri-visible-gs-indirect", 1, 1, 0, 0 },
        { "tri-stream-direct", 0, 0, stream_primitives, STREAM_PREFIX },
        { "tri-stream-direct-aligned", 0, 0, stream_primitives, sizeof(struct stream_vertex) },
        { "tri-stream-indirect", 1, 1, stream_primitives, STREAM_PREFIX },
        /* Stop after a complete triangle in the second eight-instance batch. */
        { "tri-stream-indirect-overflow", 1, 1, expected.primitives * 8 + 1, STREAM_PREFIX },
    };
    unsigned passed = 0;
    const unsigned count = sizeof(cases) / sizeof(cases[0]);
    for (unsigned i = 0; i < count; ++i) {
        test.name = cases[i].name;
        test.indexed = cases[i].indexed;
        test.indirect_args = cases[i].indirect ? indirect_args : NULL;
        struct draw_result result;
        if (cases[i].stream_limit) {
            struct stream_capture stream = create_stream_capture(device, cases[i].stream_limit,
                                                                 stream_primitives, cases[i].stream_prefix);
            ID3D11DeviceContext_GSSetShader(context, stream.shader, NULL, 0);
            result = draw_case(device, context, rtv, target, readback, vertices, &test, GEOMETRY_STATISTICS, &stream);
            ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);
            ID3D11Query_Release(stream.query);
            ID3D11Buffer_Release(stream.readback);
            ID3D11Buffer_Release(stream.buffer);
            ID3D11GeometryShader_Release(stream.shader);
        } else {
            result = draw_mixed_case(device, context, rtv, target, readback, vertices, &test, stages);
        }
        passed += result.image && result.statistics && result.stream;
    }
    ID3D11DeviceContext_IASetIndexBuffer(context, NULL, DXGI_FORMAT_UNKNOWN, 0);
    ID3D11Buffer_Release(indirect_args);
    ID3D11Buffer_Release(index_buffer);
    printf("WINETONG_D3D11_TESS_COMPAT bits=%zu cases=%u passed=%u match=%d\n",
           sizeof(void *) * 8, count, passed, passed == count);
    return passed == count;
}

int main(void)
{
#ifdef WINETONG_TEST_LOGICAL_INSTANCE
    static const char vertex_source[] =
        "void main(float3 data : INPUT, uint instance : SV_InstanceID,"
        "out float2 p : POSITION, out float f : TEXCOORD0) {"
        "p=float2(data.x, data.y*0.02 + float(instance)*0.21 - 1.66); f=data.z; }";
#endif
    static const struct tessellation_case cases[] = {
        { "tri-integer", TRIANGLE, 4, tri_hs, sizeof(tri_hs), tri_ds, sizeof(tri_ds), 1, NULL, NULL, 0 },
        { "tri-fractional-odd", TRIANGLE, 4.25f, tri_odd_hs, sizeof(tri_odd_hs), tri_ds, sizeof(tri_ds), 1, NULL, NULL, 0 },
        { "quad-fractional-even", QUAD, 3.75f, quad_hs, sizeof(quad_hs), quad_ds, sizeof(quad_ds), 1, NULL, NULL, 0 },
        { "isoline-integer", ISOLINE, 4, isoline_hs, sizeof(isoline_hs), isoline_ds, sizeof(isoline_ds), 1, NULL, NULL, 0 },
    };
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL actual;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WINETONG_D3D11_TESS_PHASE bits=%zu step=main\n", sizeof(void *) * 8);
    check(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &requested, 1,
          D3D11_SDK_VERSION, &device, &actual, &context), "create-device");
    printf("WINETONG_D3D11_TESS_PHASE bits=%zu step=device actual=%04x\n", sizeof(void *) * 8, (unsigned)actual);
    if (actual != requested)
        return 1;
    const void *vertex_code = tess_vertex;
    size_t vertex_size = sizeof(tess_vertex);
#ifdef WINETONG_TEST_LOGICAL_INSTANCE
    ID3DBlob *vs_code = compile(vertex_source, "vs_5_0");
    vertex_code = ID3D10Blob_GetBufferPointer(vs_code);
    vertex_size = ID3D10Blob_GetBufferSize(vs_code);
#endif
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11InputLayout *layout;
    const D3D11_INPUT_ELEMENT_DESC element = { "INPUT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    check(ID3D11Device_CreateVertexShader(device, vertex_code, vertex_size, NULL, &vs), "create-vertex");
    check(ID3D11Device_CreatePixelShader(device, tess_pixel, sizeof(tess_pixel), NULL, &ps), "create-pixel");
    check(ID3D11Device_CreateInputLayout(device, &element, 1, vertex_code, vertex_size, &layout), "create-input-layout");
#ifdef WINETONG_TEST_LOGICAL_INSTANCE
    ID3D10Blob_Release(vs_code);
    ID3D11InputLayout_Release(layout);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return 0;
#endif
    const UINT stride = 3 * sizeof(float), offset = 0;
    const D3D11_BUFFER_DESC vertices_desc = {
        .ByteWidth = 8 * stride, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_VERTEX_BUFFER,
    };
    ID3D11Buffer *vertices;
    check(ID3D11Device_CreateBuffer(device, &vertices_desc, NULL, &vertices), "create-vertices");
    const D3D11_RASTERIZER_DESC raster_desc = {
        .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE,
    };
    ID3D11RasterizerState *raster;
    check(ID3D11Device_CreateRasterizerState(device, &raster_desc, &raster), "create-rasterizer");
    const D3D11_VIEWPORT viewport = { .Width = WIDTH, .Height = HEIGHT, .MaxDepth = 1 };
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vertices, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);

    D3D11_TEXTURE2D_DESC desc = {
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    ID3D11Texture2D *target, *readback;
    ID3D11RenderTargetView *rtv;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &target), "create-target");
    check(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv), "create-rtv");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(ID3D11Device_CreateTexture2D(device, &desc, NULL, &readback), "create-readback");
    unsigned passed = 0, images = 0, statistics = 0;
    const int indirect_only = getenv("WINETONG_TEST_DXVK_INDIRECT_ONLY") != NULL;
    const size_t direct_cases = indirect_only ? 0 : sizeof(cases) / sizeof(cases[0]);
    UINT64 triangle_invocations = 0;
    for (size_t i = 0; i < direct_cases; i++) {
        const struct draw_result result = draw_case(device, context, rtv, target, readback, vertices, &cases[i], 0, NULL);
        if (i == 0)
            triangle_invocations = result.domain_invocations;
        passed += result.image && result.statistics;
        images += result.image;
        statistics += result.statistics;
    }
    int status = passed != direct_cases;
    if (!indirect_only && getenv("WINETONG_TEST_DXVK_STATISTICS_FIELDS"))
        status |= !check_empty_query(device, context);
    const char *mode = indirect_only ? NULL : getenv("WINETONG_TEST_DXVK_MIXED_STATISTICS");
    if (mode) {
        struct tessellation_case mixed = cases[0];
        unsigned stages = GEOMETRY_STATISTICS | COMPUTE_STATISTICS;
        mixed.name = "tri-integer-mixed";
        if (strcmp(mode, "geometry") == 0) {
            stages = GEOMETRY_STATISTICS;
            mixed.name = "tri-integer-geometry";
        } else if (strcmp(mode, "compute") == 0) {
            stages = COMPUTE_STATISTICS;
            mixed.name = "tri-integer-compute";
        } else {
            struct tessellation_case large = cases[0];
            large.name = "tri-integer-instanced";
            large.instances = LARGE_INSTANCES;
            const struct draw_result large_result = draw_case(device, context, rtv, target, readback, vertices, &large, 0, NULL);
            const UINT64 expected = triangle_invocations * LARGE_INSTANCES;
            const int large_match = large_result.image && large_result.statistics && large_result.domain_invocations == expected;
            printf("WINETONG_D3D11_TESS_LARGE instances=%u domain=%llu expected=%llu match=%d\n",
                   large.instances, large_result.domain_invocations, expected, large_match);
            status |= !large_match;
        }
        const struct draw_result result = draw_mixed_case(device, context, rtv, target, readback, vertices, &mixed, stages);
        status |= !result.image || !result.statistics;
    }
    if (!indirect_only && getenv("WINETONG_TEST_DXVK_TESS_COMPAT"))
        status |= !check_tessellation_compat(device, context, rtv, target, readback, vertices, cases[0]);
    if (indirect_only || getenv("WINETONG_TEST_DXVK_INDIRECT_TESSELLATION")) {
        const struct counted_draw draws[] = {
            { "tri-integer-indirect", 4, LARGE_INSTANCES, 19, 24, 276 },
            { "tri-fractional-odd-indirect", 4.25f, 17, 27, 37, 276 },
            { "quad-fractional-even-indirect", 3.75f, 19, 25, 32, 576 },
            { "isoline-integer-indirect", 4, 23, 20, 16, 96 },
            { "tri-integer-rounded-indirect", 7.25f, 19, 61, 96, 276 },
        };
        for (size_t i = 0; i < sizeof(draws) / sizeof(draws[0]); i++) {
            const size_t shader = i < sizeof(cases) / sizeof(cases[0]) ? i : 0;
            status |= !check_indirect_case(device, context, rtv, target, readback, vertices, cases[shader], &draws[i]);
        }
    }
    printf("WINETONG_D3D11_TESS_RESULT bits=%zu actual=%04x status=%d passed=%u images=%u statistics=%u mode=%s\n",
           sizeof(void *) * 8, (unsigned)actual, status, passed, images, statistics,
           indirect_only ? "indirect" : "full");

    ID3D11DeviceContext_ClearState(context);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(readback);
    ID3D11Texture2D_Release(target);
    ID3D11RasterizerState_Release(raster);
    ID3D11Buffer_Release(vertices);
    ID3D11InputLayout_Release(layout);
    ID3D11VertexShader_Release(vs);
    ID3D11PixelShader_Release(ps);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return status;
}
