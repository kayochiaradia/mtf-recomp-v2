// The volume of the game's sounds by group. doc: docs/dev/reference/audio.md#sound-groups
#include "sound_group.h"

#include <stdlib.h>
#include <string.h>

#include "base/cfg.h"
#include "base/cfg_hooks.h"
#include "sound_start.h"

typedef struct { uint16_t first; uint8_t group; } SoundRun;
#include "sound_groups_table.h"

#define KIND_SOUND 1u

static const char *const KEYS[SOUND_GROUPS] = {"volume-music", "volume-ball", "volume-effects",
                                               "volume-voices", "volume-umpire", "volume-crowd"};
static int g_percent[SOUND_GROUPS] = {100, 100, 100, 100, 100, 100}, g_only_ball;   // the settings' thread
static float g_gain[SOUND_GROUPS] = {1, 1, 1, 1, 1, 1};                             // atomic

static void publish(void) {
    for (int i = 0; i < SOUND_GROUPS; i++) {
        float v = (float)g_percent[i] / 100;
        v = g_only_ball && i != SOUND_BALL ? 0 : v * v;   // the same curve as the main volume (volume.c)
        __atomic_store(&g_gain[i], &v, __ATOMIC_RELAXED);
    }
}

static void on_group(void *ctx, const char *key, const char *value) {
    (void)key;
    *(int *)ctx = atoi(value);
    publish();
}

static void on_only_ball(void *ctx, const char *key, const char *value) {
    (void)ctx, (void)key;
    g_only_ball = !strcmp(value, "1");
    publish();
}

void sound_group_settings(void) {
    for (int i = 0; i < SOUND_GROUPS; i++) {
        g_percent[i] = (int)cfg_int(KEYS[i]);
        cfg_watch(KEYS[i], on_group, &g_percent[i]);
    }
    g_only_ball = cfg_bool("only-ball-sounds");
    cfg_watch("only-ball-sounds", on_only_ball, NULL);
    publish();
}

SoundGroup sound_group_of(uint32_t id) {
    uint32_t index = id & 0xffffff;
    if (id >> 24 != KIND_SOUND || index >= SOUND_COUNT) return SOUND_EFFECTS;
    int lo = 0, hi = (int)(sizeof RUNS / sizeof *RUNS);
    while (hi - lo > 1) {   // the last run that starts at or before index; the first starts at 0
        int mid = (lo + hi) / 2;
        if (RUNS[mid].first <= index) lo = mid;
        else hi = mid;
    }
    return (SoundGroup)RUNS[lo].group;
}

SoundHits sound_group_hits(uint32_t player) {
    return player == PLAYER_HITS ? SOUND_HIT : player == PLAYER_FEVER ? SOUND_FEVER_HIT : SOUND_NO_HIT;
}

uint32_t sound_group_count(void) { return SOUND_COUNT; }

uint32_t sound_group_gain_bits(uint32_t volume, uint32_t id, uint64_t object, uint32_t serial) {
    float gain, v;
    sound_start_seen(object, id, serial);
    __atomic_load(&g_gain[sound_group_of(id)], &gain, __ATOMIC_RELAXED);
    if (gain == 1) return volume;
    memcpy(&v, &volume, 4);
    v *= gain;
    memcpy(&volume, &v, 4);
    return volume;
}
