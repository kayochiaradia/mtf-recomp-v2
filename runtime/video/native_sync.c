// Native sync handles and the sync point events armed on them. doc: docs/dev/reference/movies.md#sync-handles
#include "native_sync.h"

#include <string.h>

#include "base/log.h"
#include "dispatch.h"
#include "platform/platform.h"

#define MAX_DECODERS 16
#define MAX_BUFFERS 8
#define MAX_EVENTS 64

typedef struct {
    uint32_t id;                 // 0: free
    uint32_t gen[MAX_BUFFERS];
    uint8_t filled[MAX_BUFFERS];
} SyncDecoder;
typedef struct {
    int used, armed;
    KObject *ev;
    uint32_t decoder, index, gen;
} SyncEvent;

static PlatMutex g_lock;
static SyncDecoder g_dec[MAX_DECODERS];
static SyncEvent g_ev[MAX_EVENTS];

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }

void nsync_make(uint8_t out[NSYNC_BYTES], uint32_t decoder, uint32_t index, uint32_t gen) {
    wr32(out, NSYNC_MAGIC), wr32(out + 4, decoder), wr32(out + 8, index), wr32(out + 12, gen);
}

static SyncDecoder *find(uint32_t id) {
    for (int i = 0; i < MAX_DECODERS; i++)
        if (g_dec[i].id == id) return &g_dec[i];
    return NULL;
}

// Under g_lock. 1 reached, 0 not yet.
static int reached(uint32_t decoder, uint32_t index, uint32_t gen) {
    if (!decoder) return 1;   // the empty handle
    const SyncDecoder *d = find(decoder);
    if (!d) return 1;   // finalized (or never made): nothing will fill it again
    if (d->gen[index] != gen) return d->gen[index] > gen;
    return d->filled[index];
}

int nsync_query(const uint8_t h[NSYNC_BYTES], int *is_reached) {
    static const uint8_t zero[NSYNC_BYTES];
    if (!memcmp(h, zero, NSYNC_BYTES)) {
        *is_reached = 1;
        return 1;
    }
    if (rd32(h) != NSYNC_MAGIC || rd32(h + 8) >= MAX_BUFFERS || !rd32(h + 4)) return 0;
    plat_mutex_lock(&g_lock);
    *is_reached = reached(rd32(h + 4), rd32(h + 8), rd32(h + 12));
    plat_mutex_unlock(&g_lock);
    return 1;
}

// Under g_lock: signals every armed event whose handle is now reached.
static void wake(void) {
    for (int i = 0; i < MAX_EVENTS; i++) {
        SyncEvent *e = &g_ev[i];
        if (e->used && e->armed && reached(e->decoder, e->index, e->gen)) {
            e->armed = 0;
            kern_event_signal(e->ev);
        }
    }
}

void nsync_set(uint32_t decoder, uint32_t index, uint32_t gen, int filled) {
    if (index >= MAX_BUFFERS || !decoder) rt_fatal("nsync_set: decoder %u buffer %u", decoder, index);
    plat_mutex_lock(&g_lock);
    SyncDecoder *d = find(decoder);
    if (!d && !(d = find(0))) rt_fatal("native sync: more than %d decoders at once", MAX_DECODERS);
    d->id = decoder;
    d->gen[index] = gen, d->filled[index] = (uint8_t)(filled != 0);
    wake();
    plat_mutex_unlock(&g_lock);
}

void nsync_forget(uint32_t decoder) {
    plat_mutex_lock(&g_lock);
    SyncDecoder *d = find(decoder);
    if (d) memset(d, 0, sizeof *d);
    wake();
    plat_mutex_unlock(&g_lock);
}

int nsync_event_new(KObject *ev) {
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_EVENTS; i++)
        if (!g_ev[i].used) {
            g_ev[i] = (SyncEvent){.used = 1, .ev = ev};
            plat_mutex_unlock(&g_lock);
            return i;
        }
    plat_mutex_unlock(&g_lock);
    return -1;
}

void nsync_event_free(int slot) {
    KObject *ev = NULL;
    plat_mutex_lock(&g_lock);
    if (slot >= 0 && slot < MAX_EVENTS) ev = g_ev[slot].ev, g_ev[slot] = (SyncEvent){0};
    plat_mutex_unlock(&g_lock);
    if (ev) kern_obj_unref(ev);
}

int nsync_event_arm(int slot, const uint8_t h[NSYNC_BYTES]) {
    int is_reached;
    if (slot < 0 || slot >= MAX_EVENTS || !nsync_query(h, &is_reached)) return 0;
    plat_mutex_lock(&g_lock);
    SyncEvent *e = &g_ev[slot];
    e->decoder = rd32(h + 4), e->index = rd32(h + 8), e->gen = rd32(h + 12);
    e->armed = 1;
    if (rd32(h) != NSYNC_MAGIC) e->decoder = 0;   // the empty handle: reached
    wake();
    plat_mutex_unlock(&g_lock);
    return 1;
}

void nsync_event_cancel(int slot) {
    if (slot < 0 || slot >= MAX_EVENTS) return;
    plat_mutex_lock(&g_lock);
    g_ev[slot].armed = 0;
    if (g_ev[slot].ev) kern_event_clear(g_ev[slot].ev);
    plat_mutex_unlock(&g_lock);
}

int nsync_event_count(void) {
    int n = 0;
    plat_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_EVENTS; i++) n += g_ev[i].used;
    plat_mutex_unlock(&g_lock);
    return n;
}
