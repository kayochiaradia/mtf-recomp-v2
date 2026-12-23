// The player's volume. doc: docs/dev/reference/audio.md#volume
#include "volume.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "platform/platform.h"

static int g_percent = 100, g_background_mute;   // atomic
static float g_gain = 1;                         // the audio thread's

static void on_volume(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_percent, atoi(value), __ATOMIC_RELAXED);
}

static void on_background(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    __atomic_store_n(&g_background_mute, !strcmp(value, "1"), __ATOMIC_RELAXED);
}

void volume_settings(void) {
    on_volume(NULL, NULL, cfg_str("volume"));
    on_background(NULL, NULL, cfg_str("background-mute"));
    cfg_watch("volume", on_volume, NULL);
    cfg_watch("background-mute", on_background, NULL);
}

float volume_wanted(int percent, int background_mute, int window_open, int focused) {
    if (background_mute && window_open && !focused) return 0;
    float v = (float)(percent < 0 ? 0 : percent > 100 ? 100 : percent) / 100;
    return v * v;   // half on the slider sounds like about half; half the amplitude is only 6 dB down
}

void volume_apply(int16_t *pcm, int channels, int n, float *gain, float wanted) {
    if (*gain == 1 && wanted == 1) return;   // 100: the game's samples bit for bit
    float at = *gain, step = (wanted - at) / (float)n;
    for (int i = 0; i < n; i++) {
        at += step;
        for (int c = 0; c < channels; c++) pcm[i * channels + c] = (int16_t)((float)pcm[i * channels + c] * at);
    }
    *gain = wanted;
}

void volume_frame(int16_t *pcm, int channels, int n) {
    PlatWindowState w = {0};
    int mute = __atomic_load_n(&g_background_mute, __ATOMIC_RELAXED);
    if (mute) plat_window_state(&w);
    volume_apply(pcm, channels, n, &g_gain, volume_wanted(__atomic_load_n(&g_percent, __ATOMIC_RELAXED), mute, w.open, w.focused));
}
