/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <d3d11.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum { query_timeout_ms = 5000 };

static int check_d3d10(int dxvk_262)
{
    ID3D10Device *device = NULL;
    ID3D10Query *query = NULL;
    const D3D10_QUERY_DESC desc = { .Query = D3D10_QUERY_PIPELINE_STATISTICS };
    const D3D11_QUERY_DATA_PIPELINE_STATISTICS zero = { 0 };
    D3D11_QUERY_DATA_PIPELINE_STATISTICS storage;
    HRESULT hr = D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0,
                                   D3D10_SDK_VERSION, &device);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateQuery(device, &desc, &query);
    if (FAILED(hr)) {
        printf("D3D10_QUERY_CREATE hr=%08lx\n", (unsigned long)hr);
        if (device)
            ID3D10Device_Release(device);
        return 1;
    }

    ID3D10Query_Begin(query);
    ID3D10Query_End(query);
    ID3D10Device_Flush(device);

    const UINT size = ID3D10Query_GetDataSize(query);
    const UINT expected = sizeof(D3D10_QUERY_DATA_PIPELINE_STATISTICS);
    memset(&storage, 0x55, sizeof(storage));
    const ULONGLONG start = GetTickCount64();
    do {
        hr = ID3D10Query_GetData(query, &storage, expected, 0);
        if (hr == S_FALSE)
            Sleep(1);
    } while (hr == S_FALSE && GetTickCount64() - start < query_timeout_ms);
    const HRESULT documented_hr = hr;
    const int documented_matches = memcmp(&storage, &zero, expected) == 0;
    const int documented_tail_unchanged = storage.CSInvocations == UINT64_C(0x5555555555555555);

    if (size == sizeof(storage)) {
        memset(&storage, 0x55, sizeof(storage));
        const ULONGLONG reported_start = GetTickCount64();
        do {
            hr = ID3D10Query_GetData(query, &storage, size, 0);
            if (hr == S_FALSE)
                Sleep(1);
        } while (hr == S_FALSE && GetTickCount64() - reported_start < query_timeout_ms);
    }
    const int reported_matches = memcmp(&storage, &zero, sizeof(storage)) == 0;
    printf("D3D10_QUERY_ABI documented=%u reported=%u documented_hr=%08lx reported_hr=%08lx"
           " IAVertices=%" PRIu64 " CSInvocations=%" PRIu64 "\n",
           expected, size, (unsigned long)documented_hr, (unsigned long)hr,
           (uint64_t)storage.IAVertices, (uint64_t)storage.CSInvocations);
    ID3D10Query_Release(query);
    ID3D10Device_Release(device);
    if (!dxvk_262 && size == expected)
        return documented_hr != S_OK || !documented_matches || !documented_tail_unchanged;
    /* Official DXVK 2.6.2 exposes the underlying D3D11 result in its D3D10 wrapper. */
    return size != sizeof(storage) || documented_hr != E_INVALIDARG ||
           !documented_tail_unchanged || hr != S_OK || !reported_matches;
}

static int check_d3d11(void)
{
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D11Query *query = NULL;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const D3D11_QUERY_DESC desc = { .Query = D3D11_QUERY_PIPELINE_STATISTICS };
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1,
                                   D3D11_SDK_VERSION, &device, NULL, &context);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateQuery(device, &desc, &query);
    if (FAILED(hr)) {
        printf("D3D11_QUERY_CREATE hr=%08lx\n", (unsigned long)hr);
        if (context)
            ID3D11DeviceContext_Release(context);
        if (device)
            ID3D11Device_Release(device);
        return 1;
    }

    D3D11_QUERY_DATA_PIPELINE_STATISTICS storage;
    const D3D11_QUERY_DATA_PIPELINE_STATISTICS zero = { 0 };
    memset(&storage, 0x55, sizeof(storage));
    ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_Flush(context);
    const ULONGLONG start = GetTickCount64();
    do {
        hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query,
                                        &storage, sizeof(storage), 0);
        if (hr == S_FALSE)
            Sleep(1);
    } while (hr == S_FALSE && GetTickCount64() - start < query_timeout_ms);
    const UINT size = ID3D11Query_GetDataSize(query);
    const int matches = memcmp(&storage, &zero, sizeof(storage)) == 0;
    printf("D3D11_QUERY_ABI reported=%u hr=%08lx empty_matches=%d\n",
           size, (unsigned long)hr, matches);
    ID3D11Query_Release(query);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return size != sizeof(storage) || hr != S_OK || !matches;
}

int main(int argc, char **argv)
{
    const int dxvk_262 = argc == 2 && !strcmp(argv[1], "--dxvk-2.6.2");
    if (argc != 1 && !dxvk_262)
        return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    const int d3d10 = check_d3d10(dxvk_262);
    return d3d10 | check_d3d11();
}
