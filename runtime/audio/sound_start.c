// See sound_start.h. doc: docs/dev/reference/audio.md#when-a-sound-starts
#include "sound_start.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/draw_skip.h"
#include "base/log.h"
#include "platform/platform.h"
#include "sound_group.h"

#define PLAYING 96               // the game's renderer has 96 voices
#define KEPT 32

static struct {
    int want;                    // atomic
    int busy;                    // atomic: one caller at a time; the game has one such thread, another would pass by
    struct { uint64_t object, ns; uint32_t serial; } on[PLAYING];
    SoundStart kept[KEPT];
    uint32_t head, tail;         // atomic: the writer's; the reader's
    int log_state;               // atomic: 0 not asked, 1 open, -1 none
    FILE *log;                   // MTF_DIAG_SOUND_STARTS=file: every start, whatever its group
} g;

static int logging(void) {
    int s = __atomic_load_n(&g.log_state, __ATOMIC_ACQUIRE);
    if (s) return s > 0;
    if (__atomic_exchange_n(&g.busy, 1, __ATOMIC_ACQUIRE)) return 0;
    const char *path = getenv("MTF_DIAG_SOUND_STARTS");
    if (path && *path && (g.log = fopen(path, "w"))) {
        setvbuf(g.log, NULL, _IOFBF, 1 << 16);
        fprintf(g.log, "# step\tms\tnumber\tgroup\n");
    } else if (path && *path) {
        rt_say("audio: cannot write the sounds' starts %s; the run goes on without them", path);
    }
    __atomic_store_n(&g.log_state, g.log ? 1 : -1, __ATOMIC_RELEASE);
    __atomic_store_n(&g.busy, 0, __ATOMIC_RELEASE);
    return g.log != NULL;
}

// 1: the object plays another sound than when it was last seen. No clock decides it: a sound is seen once a step, and
// the same object may play the same number again on the next one.
static int fresh(uint64_t object, uint32_t serial, uint64_t now) {
    int at = 0;
    for (int i = 0; i < PLAYING; i++) {
        if (g.on[i].object == object) {
            int is = g.on[i].serial != serial;
            g.on[i].serial = serial, g.on[i].ns = now;
            return is;
        }
        if (g.on[i].ns < g.on[at].ns) at = i;   // the one unseen for longest gives its place
    }
    g.on[at].object = object, g.on[at].serial = serial, g.on[at].ns = now;
    return 1;
}

static void seen(uint64_t now, uint64_t object, uint32_t id, uint32_t serial) {
    int want = __atomic_load_n(&g.want, __ATOMIC_RELAXED), ball = sound_group_of(id) == SOUND_BALL;
    if (!g.log && !ball) return;
    if (__atomic_exchange_n(&g.busy, 1, __ATOMIC_ACQUIRE)) return;
    if (fresh(object, serial, now)) {
        uint32_t number = id & 0xffffff, head = __atomic_load_n(&g.head, __ATOMIC_RELAXED);
        if (g.log)
            fprintf(g.log, "%llu\t%.2f\t%u\t%d\n", (unsigned long long)draw_skip_step(), (double)now / 1e6, number,
                    (int)sound_group_of(id));
        if (want && ball && head - __atomic_load_n(&g.tail, __ATOMIC_ACQUIRE) < KEPT) {
            g.kept[head % KEPT] = (SoundStart){number, now};
            __atomic_store_n(&g.head, head + 1, __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&g.busy, 0, __ATOMIC_RELEASE);
}

void sound_start_seen(uint64_t object, uint32_t id, uint32_t serial) {
    if (id >> 24 != 1) return;   // -1: no number yet
    if (!logging() && !__atomic_load_n(&g.want, __ATOMIC_RELAXED)) return;
    seen(plat_now_ns(), object, id, serial);
}

void sound_start_want(int on) {
    if (__atomic_exchange_n(&g.want, on, __ATOMIC_RELAXED) == on || !on) return;
    __atomic_store_n(&g.tail, __atomic_load_n(&g.head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
}

int sound_start_next(SoundStart *out) {
    uint32_t tail = __atomic_load_n(&g.tail, __ATOMIC_RELAXED);
    if (tail == __atomic_load_n(&g.head, __ATOMIC_ACQUIRE)) return 0;
    *out = g.kept[tail % KEPT];
    __atomic_store_n(&g.tail, tail + 1, __ATOMIC_RELEASE);
    return 1;
}

void sound_start_report(void) {
    if (__atomic_load_n(&g.log_state, __ATOMIC_ACQUIRE) > 0) fflush(g.log);
}

void sound_start_seen_at(uint64_t now_ns, uint64_t object, uint32_t id, uint32_t serial) {
    seen(now_ns, object, id, serial);
}
