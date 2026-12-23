// Audio output on Windows: WASAPI, shared mode, on the default render device. doc: docs/dev/reference/audio-sink.md
//
// Written for mtf-recomp-v2 from Microsoft's WASAPI documentation (IMMDeviceEnumerator, IAudioClient in shared mode
// with AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, IAudioRenderClient). The device's buffer is filled by plat_audio_write; the
// frames it has played are those written minus the padding still queued (IAudioClient::GetCurrentPadding).
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/platform.h"

// The interface ids (their values are the Windows SDK's), here so no extra import library is needed.
static const GUID CLSID_Enumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID IID_Enumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID IID_Client = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID IID_Render = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
static const GUID SUBTYPE_PCM = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

#define BUFFER_100NS 1000000   // 100 ms of device buffer

struct PlatAudio {
    IMMDevice *dev;
    IAudioClient *client;
    IAudioRenderClient *render;
    UINT32 frames;            // the buffer's size
    int channels, started, period;   // period: the audio engine's pass, in frames (GetDevicePeriod's default)
    uint64_t written;
};

static IMMDevice *default_device(char *why, size_t cap) {
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);   // S_FALSE or RPC_E_CHANGED_MODE: COM is usable either way
    HRESULT hr = CoCreateInstance(&CLSID_Enumerator, NULL, CLSCTX_ALL, &IID_Enumerator, (void **)&en);
    if (FAILED(hr)) {
        snprintf(why, cap, "the Windows audio service did not answer (CoCreateInstance %#lx)", (unsigned long)hr);
        return NULL;
    }
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    IMMDeviceEnumerator_Release(en);
    if (FAILED(hr)) snprintf(why, cap, "no default audio output device (%#lx)", (unsigned long)hr);
    return SUCCEEDED(hr) ? dev : NULL;
}

int plat_audio_device_channels(void) {
    char why[128];
    IMMDevice *dev = default_device(why, sizeof why);
    if (!dev) return 0;
    IAudioClient *client = NULL;
    WAVEFORMATEX *mix = NULL;
    int n = 0;
    if (SUCCEEDED(IMMDevice_Activate(dev, &IID_Client, CLSCTX_ALL, NULL, (void **)&client)) &&
        SUCCEEDED(IAudioClient_GetMixFormat(client, &mix))) {
        n = mix->nChannels;
        CoTaskMemFree(mix);
    }
    if (client) IAudioClient_Release(client);
    IMMDevice_Release(dev);
    return n;
}

PlatAudio *plat_audio_open(int rate, int channels, char *why, size_t cap) {
    PlatAudio *a = calloc(1, sizeof *a);
    if (!a) {
        snprintf(why, cap, "no host memory");
        return NULL;
    }
    a->channels = channels;
    a->dev = default_device(why, cap);
    if (!a->dev) {
        free(a);
        return NULL;
    }
    HRESULT hr = IMMDevice_Activate(a->dev, &IID_Client, CLSCTX_ALL, NULL, (void **)&a->client);
    if (SUCCEEDED(hr)) {
        WAVEFORMATEXTENSIBLE f = {0};
        f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        f.Format.nChannels = (WORD)channels;
        f.Format.nSamplesPerSec = (DWORD)rate;
        f.Format.wBitsPerSample = 16;
        f.Format.nBlockAlign = (WORD)(channels * 2);
        f.Format.nAvgBytesPerSec = (DWORD)(rate * channels * 2);
        f.Format.cbSize = sizeof f - sizeof f.Format;
        f.Samples.wValidBitsPerSample = 16;
        f.dwChannelMask = channels == 6 ? 0x3F : channels == 1 ? 0x4 : 0x3;   // 5.1 (back), mono (center), stereo
        f.SubFormat = SUBTYPE_PCM;
        DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = IAudioClient_Initialize(a->client, AUDCLNT_SHAREMODE_SHARED, flags, BUFFER_100NS, 0,
                                     (WAVEFORMATEX *)&f, NULL);
    }
    if (SUCCEEDED(hr)) hr = IAudioClient_GetBufferSize(a->client, &a->frames);
    REFERENCE_TIME def = 0, min = 0;   // 100 ns units
    if (SUCCEEDED(hr) && SUCCEEDED(IAudioClient_GetDevicePeriod(a->client, &def, &min)))
        a->period = (int)(def * rate / 10000000);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(a->client, &IID_Render, (void **)&a->render);
    if (FAILED(hr)) {
        snprintf(why, cap, "the default audio device refused %d channels of 16-bit PCM at %d Hz (%#lx)", channels,
                 rate, (unsigned long)hr);
        plat_audio_close(a);
        return NULL;
    }
    return a;
}

int plat_audio_write(PlatAudio *a, const int16_t *frames, int n) {
    UINT32 pad = 0;
    if (FAILED(IAudioClient_GetCurrentPadding(a->client, &pad))) return 0;
    UINT32 room = a->frames - pad, k = (UINT32)n < room ? (UINT32)n : room;
    BYTE *dst = NULL;
    if (!k || FAILED(IAudioRenderClient_GetBuffer(a->render, k, &dst))) return 0;
    memcpy(dst, frames, (size_t)k * (size_t)a->channels * 2);
    IAudioRenderClient_ReleaseBuffer(a->render, k, 0);
    a->written += k;
    if (!a->started && SUCCEEDED(IAudioClient_Start(a->client))) a->started = 1;
    return (int)k;
}

uint64_t plat_audio_played(PlatAudio *a) {
    UINT32 pad = 0;
    if (FAILED(IAudioClient_GetCurrentPadding(a->client, &pad))) return a->written;
    return a->written - pad;
}

int plat_audio_period(PlatAudio *a) { return a->period; }

int plat_audio_lost(PlatAudio *a) {
    UINT32 pad;
    if (IAudioClient_GetCurrentPadding(a->client, &pad) == AUDCLNT_E_DEVICE_INVALIDATED) return 1;
    char why[128];
    IMMDevice *dev = default_device(why, sizeof why);
    if (!dev) return 0;   // no default device: this one plays until it fails
    LPWSTR mine = NULL, other = NULL;
    int lost = SUCCEEDED(IMMDevice_GetId(a->dev, &mine)) && SUCCEEDED(IMMDevice_GetId(dev, &other)) &&
               wcscmp(mine, other) != 0;
    CoTaskMemFree(mine);
    CoTaskMemFree(other);
    IMMDevice_Release(dev);
    return lost;
}

void plat_audio_close(PlatAudio *a) {
    if (!a) return;
    if (a->client && a->started) IAudioClient_Stop(a->client);
    if (a->render) IAudioRenderClient_Release(a->render);
    if (a->client) IAudioClient_Release(a->client);
    if (a->dev) IMMDevice_Release(a->dev);
    free(a);
}
