// SPDX-License-Identifier: GPL-2.0-or-later
/* Plays a two-second 1 kHz sine through waveOut and reports the result in a
 * message box. Both PE32+ and PE32 builds are used to verify that the guest
 * virtio-snd device reaches Wine's winealsa driver. */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <wchar.h>

#define SAMPLE_RATE 48000
#define SECONDS 2
#define FREQUENCY 1000
#define AMPLITUDE 12000

static void report(const wchar_t *text)
{
    MessageBoxW(NULL, text, L"WineTong audio probe", MB_OK | MB_ICONINFORMATION);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command, int show)
{
    (void)instance;
    (void)previous;
    (void)command;
    (void)show;

    WAVEFORMATEX format;
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 1;
    format.nSamplesPerSec = SAMPLE_RATE;
    format.wBitsPerSample = 16;
    format.nBlockAlign = (WORD)(format.nChannels * format.wBitsPerSample / 8);
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    format.cbSize = 0;

    HWAVEOUT device = NULL;
    MMRESULT result = waveOutOpen(&device, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL);
    if (result != MMSYSERR_NOERROR) {
        wchar_t text[128];
        swprintf(text, 128, L"waveOutOpen failed: %u", (unsigned)result);
        report(text);
        return 1;
    }

    const DWORD samples = SAMPLE_RATE * SECONDS;
    short *samples_buffer = (short *)calloc(samples, sizeof(*samples_buffer));
    if (samples_buffer == NULL) {
        waveOutClose(device);
        report(L"out of memory");
        return 1;
    }
    for (DWORD index = 0; index < samples; ++index) {
        samples_buffer[index] =
            (short)(AMPLITUDE * sin(2.0 * 3.14159265358979323846 * FREQUENCY * index / SAMPLE_RATE));
    }

    WAVEHDR header;
    ZeroMemory(&header, sizeof(header));
    header.lpData = (LPSTR)samples_buffer;
    header.dwBufferLength = samples * sizeof(*samples_buffer);
    result = waveOutPrepareHeader(device, &header, sizeof(header));
    if (result == MMSYSERR_NOERROR)
        result = waveOutWrite(device, &header, sizeof(header));
    if (result == MMSYSERR_NOERROR) {
        while (!(header.dwFlags & WHDR_DONE))
            Sleep(20);
        waveOutUnprepareHeader(device, &header, sizeof(header));
        report(L"played a two-second 1 kHz sine");
    } else {
        wchar_t text[128];
        swprintf(text, 128, L"waveOut playback failed: %u", (unsigned)result);
        report(text);
    }
    waveOutClose(device);
    free(samples_buffer);
    return 0;
}
