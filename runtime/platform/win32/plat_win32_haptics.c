// The volume of a wired DualSense's audio output on Windows (platform.h, plat_haptics_hold).
// doc: docs/dev/reference/input.md#a-wired-dualsenses-volume
//
// By cable a DualSense is a 4-channel audio device: channels 1 and 2 are its speaker, 3 and 4 the two voice coils that
// make HD rumble. Windows keeps one volume for the four, so at 0 the controller is silent and still. The need is
// RenHDrum's finding (docs/integration/longshot-0.6.0-changes.md, section 6); the code is ours, from Microsoft's
// documentation of IMMDeviceEnumerator and IAudioEndpointVolume.
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audioclient.h>
#include <stdio.h>
#include <string.h>

#include "platform/platform.h"

// Their values are the Windows SDK's, here so no extra import library is needed (as plat_win32_audio.c).
static const GUID ENUMERATOR = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID IENUMERATOR = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID ICLIENT = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID IVOLUME = {0x5CDF2C82, 0x841E, 0x4546, {0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A}};
static const PROPERTYKEY FRIENDLY_NAME = {
    {0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

// One row per controller seen in the run. `owed`: its volume was raised and not given back yet. A row whose cable was
// pulled stays owed: Windows kept our 100 % for it, so the player's value waits here until it is plugged in again.
enum { SEEN = 8 };   // RenHDrum's bridge plays at most 8 controllers
static struct {
    WCHAR id[160];
    float volume;
    BOOL mute;
    int owed;
    IAudioEndpointVolume *held;
} g[SEEN];

static int is_controller(IMMDevice *dev) {
    IPropertyStore *store = NULL;
    IAudioClient *client = NULL;
    WAVEFORMATEX *mix = NULL;
    PROPVARIANT name;
    int yes = 0;
    PropVariantInit(&name);
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &store))) {
        if (SUCCEEDED(IPropertyStore_GetValue(store, &FRIENDLY_NAME, &name)) && name.vt == VT_LPWSTR)
            yes = wcsstr(name.pwszVal, L"DualSense") || wcsstr(name.pwszVal, L"Wireless Controller");
        PropVariantClear(&name);
        IPropertyStore_Release(store);
    }
    if (!yes) return 0;
    // The channels tell it from a headset on another maker's "Wireless Controller", which has no voice coils there.
    yes = 0;
    if (SUCCEEDED(IMMDevice_Activate(dev, &ICLIENT, CLSCTX_ALL, NULL, (void **)&client))) {
        if (SUCCEEDED(IAudioClient_GetMixFormat(client, &mix))) yes = mix->nChannels >= 4;
        CoTaskMemFree(mix);
        IAudioClient_Release(client);
    }
    return yes;
}

static int is_default(IMMDeviceEnumerator *en, const WCHAR *id) {
    int yes = 0;
    for (int role = eConsole; role <= eMultimedia && !yes; role++) {
        IMMDevice *dev = NULL;
        LPWSTR other = NULL;
        if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, (ERole)role, &dev))) continue;
        if (SUCCEEDED(IMMDevice_GetId(dev, &other))) yes = !wcscmp(other, id);
        CoTaskMemFree(other);
        IMMDevice_Release(dev);
    }
    return yes;
}

// 1 when it raised this output now; 0 when it holds it already or cannot.
static int raise(IMMDevice *dev, const WCHAR *id, char *said, size_t cap) {
    int k = 0;
    while (k < SEEN && g[k].id[0] && wcscmp(g[k].id, id)) k++;
    if (k == SEEN || g[k].held || wcslen(id) >= sizeof g[k].id / sizeof(WCHAR)) return 0;
    IAudioEndpointVolume *v = NULL;
    float volume = 1;
    BOOL mute = FALSE;
    if (FAILED(IMMDevice_Activate(dev, &IVOLUME, CLSCTX_ALL, NULL, (void **)&v))) return 0;
    if (FAILED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(v, &volume)) ||
        FAILED(IAudioEndpointVolume_GetMute(v, &mute)) ||
        FAILED(IAudioEndpointVolume_SetMasterVolumeLevelScalar(v, 1, NULL)) ||
        FAILED(IAudioEndpointVolume_SetMute(v, FALSE, NULL))) {
        IAudioEndpointVolume_Release(v);
        return 0;
    }
    wcscpy(g[k].id, id);
    if (!g[k].owed) g[k].volume = volume, g[k].mute = mute;
    g[k].owed = 1, g[k].held = v;
    snprintf(said, cap, "from %d%%%s", (int)(g[k].volume * 100 + 0.5f), g[k].mute ? ", muted," : "");
    return 1;
}

// doc: docs/dev/reference/input.md#a-wired-dualsenses-volume
PlatHaptics plat_haptics_hold(char *said, size_t cap) {
    IMMDeviceEnumerator *en = NULL;
    IMMDeviceCollection *all = NULL;
    UINT n = 0;
    PlatHaptics result = PLAT_HAPTICS_NONE;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);   // S_FALSE or RPC_E_CHANGED_MODE: COM is usable either way
    if (FAILED(CoCreateInstance(&ENUMERATOR, NULL, CLSCTX_ALL, &IENUMERATOR, (void **)&en))) return result;
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &all)))
        IMMDeviceCollection_GetCount(all, &n);
    for (UINT i = 0; i < n; i++) {
        IMMDevice *dev = NULL;
        LPWSTR id = NULL;
        if (FAILED(IMMDeviceCollection_Item(all, i, &dev))) continue;
        if (is_controller(dev) && SUCCEEDED(IMMDevice_GetId(dev, &id))) {
            if (is_default(en, id)) result = result == PLAT_HAPTICS_HELD ? result : PLAT_HAPTICS_DEFAULT;
            else if (raise(dev, id, said, cap)) result = PLAT_HAPTICS_HELD;
        }
        CoTaskMemFree(id);
        IMMDevice_Release(dev);
    }
    if (all) IMMDeviceCollection_Release(all);
    IMMDeviceEnumerator_Release(en);
    return result;
}

int plat_haptics_held(void) {
    int n = 0;
    for (int k = 0; k < SEEN; k++) {
        float now;
        if (!g[k].held) continue;
        if (FAILED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(g[k].held, &now))) {   // unplugged: still owed
            IAudioEndpointVolume_Release(g[k].held);
            g[k].held = NULL;
            continue;
        }
        n++;
    }
    return n;
}

void plat_haptics_release(void) {
    for (int k = 0; k < SEEN; k++) {
        float now = 1;
        if (!g[k].held) continue;
        // A volume the player set meanwhile is theirs and stays.
        HRESULT hr = IAudioEndpointVolume_GetMasterVolumeLevelScalar(g[k].held, &now);
        if (SUCCEEDED(hr) && now > 0.995f) {
            hr = IAudioEndpointVolume_SetMasterVolumeLevelScalar(g[k].held, g[k].volume, NULL);
            if (SUCCEEDED(hr) && g[k].mute) hr = IAudioEndpointVolume_SetMute(g[k].held, TRUE, NULL);
        }
        if (SUCCEEDED(hr)) g[k].owed = 0;
        IAudioEndpointVolume_Release(g[k].held);
        g[k].held = NULL;
    }
}
