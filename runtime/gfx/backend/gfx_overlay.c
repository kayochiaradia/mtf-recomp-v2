// The overlay of the run and the null overlay; the three-copy mailbox implementations hand lists through (see
// gfx_overlay.h). doc: docs/dev/reference/ui.md#the-overlay-interface
#include "gfx_overlay.h"

#include <stdlib.h>
#include <string.h>

static void null_show(const OvList *list) { (void)list; }
static int null_target(uint32_t *w, uint32_t *h) { return *w = *h = 0, 0; }
static void null_stats(OvStats *out) { memset(out, 0, sizeof *out); }
const GfxOverlay gfx_null_overlay = {"none", null_show, null_target, null_stats};

static const GfxOverlay *g_overlay = &gfx_null_overlay;
const GfxOverlay *gfx_overlay(void) { return __atomic_load_n(&g_overlay, __ATOMIC_ACQUIRE); }
void gfx_overlay_set(const GfxOverlay *o) { __atomic_store_n(&g_overlay, o ? o : &gfx_null_overlay, __ATOMIC_RELEASE); }

// Grows *p to hold n items of `size` bytes (doubling); counts the allocations. 0 when out of memory.
static int grow(void **p, uint32_t *cap, uint32_t n, size_t size, uint64_t *allocs) {
    if (n <= *cap) return 1;
    uint32_t c = *cap ? *cap : 256;
    while (c < n) c *= 2;
    void *q = realloc(*p, (size_t)c * size);
    if (!q) return 0;
    *p = q, *cap = c, ++*allocs;
    return 1;
}

// The rows of texture t the consumer has not uploaded yet, copied into the list's copy.
static void copy_bands(OvMailbox *m, OvCopy *c, int t, const OvTexture *x) {
    c->band_y0[t] = c->band_y1[t] = 0;
    if (!x || !x->pixels) return;
    uint64_t have = __atomic_load_n(&m->uploaded[t], __ATOMIC_ACQUIRE);
    uint64_t epoch = __atomic_load_n(&m->uploaded_epoch[t], __ATOMIC_ACQUIRE);
    uint32_t bands = x->h / OV_BAND, lo = bands, hi = 0;
    for (uint32_t b = 0; b < bands; b++)
        if (epoch != x->epoch || x->band_version[b] > have) {
            if (lo == bands) lo = b;
            hi = b + 1;
        }
    c->tex_w[t] = x->w, c->tex_h[t] = x->h, c->tex_bpp[t] = x->bpp, c->tex_version[t] = x->version;
    c->tex_epoch[t] = x->epoch;
    if (lo >= hi) return;
    uint64_t row = (uint64_t)x->w * x->bpp, n = (uint64_t)(hi - lo) * OV_BAND * row;
    if (n > c->bands_cap[t]) {
        uint8_t *q = realloc(c->bands[t], n);
        if (!q) return;
        c->bands[t] = q, c->bands_cap[t] = n, m->allocs++;
    }
    memcpy(c->bands[t], x->pixels + (uint64_t)lo * OV_BAND * row, n);
    c->band_y0[t] = lo * OV_BAND, c->band_y1[t] = hi * OV_BAND;
}

void ov_mailbox_put(OvMailbox *m, const OvList *list) {
    if (!m->producer && !m->consumer && !m->middle) m->middle = 1, m->consumer = 2;   // first use
    OvCopy *c = &m->copy[m->producer];
    c->hidden = !list;
    memset(&c->list, 0, sizeof c->list);
    for (int t = 0; t < OV_TEXTURES; t++) c->band_y0[t] = c->band_y1[t] = 0;
    if (list && grow((void **)&c->v, &c->cap_v, list->nv, sizeof *c->v, &m->allocs) &&
        grow((void **)&c->idx, &c->cap_i, list->ni, sizeof *c->idx, &m->allocs) &&
        grow((void **)&c->cmd, &c->cap_c, list->ncmd, sizeof *c->cmd, &m->allocs)) {
        c->list = *list;
        memcpy(c->v, list->v, (size_t)list->nv * sizeof *c->v);
        memcpy(c->idx, list->idx, (size_t)list->ni * sizeof *c->idx);
        memcpy(c->cmd, list->cmd, (size_t)list->ncmd * sizeof *c->cmd);
        c->list.v = c->v, c->list.idx = c->idx, c->list.cmd = c->cmd;
        for (int t = 0; t < OV_TEXTURES; t++) copy_bands(m, c, t, list->tex[t]), c->list.tex[t] = NULL;
    } else if (list) {
        c->hidden = 1;   // out of memory: shown as nothing rather than half
    }
    if (c->hidden) m->hides++;
    else m->lists++;
    int old = __atomic_exchange_n(&m->middle, m->producer | OV_FRESH, __ATOMIC_ACQ_REL);
    m->producer = old & 3;
}

OvCopy *ov_mailbox_take(OvMailbox *m) {
    if (!(__atomic_load_n(&m->middle, __ATOMIC_ACQUIRE) & OV_FRESH)) return NULL;
    int old = __atomic_exchange_n(&m->middle, m->consumer, __ATOMIC_ACQ_REL);
    m->consumer = old & 3;
    return &m->copy[m->consumer];
}

void ov_mailbox_uploaded(OvMailbox *m, int t, uint64_t version, uint64_t epoch) {
    __atomic_store_n(&m->uploaded_epoch[t], epoch, __ATOMIC_RELEASE);
    __atomic_store_n(&m->uploaded[t], version, __ATOMIC_RELEASE);
}

void ov_mailbox_free(OvMailbox *m) {
    for (int i = 0; i < 3; i++) {
        OvCopy *c = &m->copy[i];
        free(c->v), free(c->idx), free(c->cmd);
        for (int t = 0; t < OV_TEXTURES; t++) free(c->bands[t]);
    }
    memset(m, 0, sizeof *m);
}
