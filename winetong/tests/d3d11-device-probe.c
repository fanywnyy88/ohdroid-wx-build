/* SPDX-License-Identifier: GPL-2.0-or-later */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>

int main(void)
{
    static const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1
    };
    int result = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i) {
        ID3D11Device *device = NULL;
        D3D_FEATURE_LEVEL actual = 0;
        const HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &levels[i],
                                           1, D3D11_SDK_VERSION, &device, &actual, NULL);
        printf("WINETONG_D3D11_DEVICE requested=%04x actual=%04x hr=%08lx\n",
               (unsigned int)levels[i], (unsigned int)actual, (unsigned long)hr);
        if (device) ID3D11Device_Release(device);
        if (i == 1 && (FAILED(hr) || actual != levels[i])) result = 1;
    }
    printf("WINETONG_D3D11_RESULT status=%d\n", result);
    return result;
}
