// The last changes the system reported on its monitors: one writer (the window's thread), any reader.
// doc: docs/dev/reference/window.md#monitors-that-come-and-go
#pragma once
#include "platform/platform.h"

enum { PLAT_DISPLAY_KEPT = 64 };
typedef struct {
    PlatMutex lock;                          // the ring; the counts are read without it
    uint32_t total, count[PLAT_DISPLAY_KINDS];
    PlatDisplayEvent ring[PLAT_DISPLAY_KEPT];
} PlatDisplayLog;

static inline void plat_display_note(PlatDisplayLog *l, PlatDisplayEvent e) {
    plat_mutex_lock(&l->lock);
    l->ring[l->total % PLAT_DISPLAY_KEPT] = e;
    __atomic_add_fetch(&l->count[e.kind], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&l->total, l->total + 1, __ATOMIC_RELEASE);
    plat_mutex_unlock(&l->lock);
}

// The n-th event since the start (from 0). 0 when it has not happened, or later ones took its place.
static inline int plat_display_nth(PlatDisplayLog *l, uint32_t n, PlatDisplayEvent *out) {
    plat_mutex_lock(&l->lock);
    uint32_t back = l->total - n;   // 1: the newest
    int kept = back >= 1 && back <= PLAT_DISPLAY_KEPT;
    if (kept) *out = l->ring[n % PLAT_DISPLAY_KEPT];
    plat_mutex_unlock(&l->lock);
    return kept;
}
